#pragma once
#include "../../../processor/Ui/StudioModal.h"
#include "Audio/MeasurementAudioEngine.h"
#include "UiTheme.h"
namespace xtc
{
class MeasurementChannelLevels final:public juce::Component
{
public:
    explicit MeasurementChannelLevels(MeasurementAudioEngine& engineToUse):engine(engineToUse)
    {
        note.setText(juce::String::fromUTF8("측정 전용 레벨 조정입니다. 복원한 IR에서는 실제 자극 신호 게인을 제거합니다. 그룹 검증에는 공통 레벨만 사용합니다."),juce::dontSendNotification);
        addAndMakeVisible(note);viewport.setViewedComponent(&content,false);addAndMakeVisible(viewport);
        const auto* device=engine.getDeviceManager().getCurrentAudioDevice();
        const int count=std::clamp(engine.isProcessorIntegrated()?engine.getProcessorOutputChannelCount():device?device->getActiveOutputChannels().countNumberOfSetBits():2,1,128);
        for(int i=0;i<count;++i)
        {
            auto label=std::make_unique<juce::Label>();label->setText(juce::String::fromUTF8("출력 ")+juce::String(i+1),juce::dontSendNotification);label->setBounds(0,i*36,100,30);content.addAndMakeVisible(*label);
            auto slider=std::make_unique<juce::Slider>(juce::Slider::LinearHorizontal,juce::Slider::TextBoxRight);
            slider->setRange(-36,12,.1);slider->setTextValueSuffix(" dB");slider->setValue(engine.getMeasurementChannelTrimDb(i),juce::dontSendNotification);
            slider->setBounds(100,i*36,380,30);ui::styleSliderTextBox(*slider);
            slider->onValueChange=[this,i,control=slider.get()]{if(!engine.setMeasurementChannelTrimDb(i,control->getValue()))control->setValue(engine.getMeasurementChannelTrimDb(i),juce::dontSendNotification);};
            content.addAndMakeVisible(*slider);labels.push_back(std::move(label));sliders.push_back(std::move(slider));
        }
        content.setSize(480,count*36);setSize(520,std::min(520,90+count*36));
    }
    void resized() override{auto area=getLocalBounds().reduced(12);note.setBounds(area.removeFromTop(60));viewport.setBounds(area);}
    static void show(MeasurementAudioEngine& engine,juce::Component& anchor)
    {
        if(!engine.isMeasurementWorkflowBusy())
            ui::StudioModal::show(anchor,juce::String::fromUTF8("측정 출력 레벨"),std::make_unique<MeasurementChannelLevels>(engine));
    }
private:
    MeasurementAudioEngine& engine;juce::Label note;juce::Component content;juce::Viewport viewport;
    std::vector<std::unique_ptr<juce::Slider>> sliders;std::vector<std::unique_ptr<juce::Label>> labels;
};
}
