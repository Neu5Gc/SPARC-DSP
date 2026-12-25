#pragma once
#include "JuceIncludes.h"
#include "SpatialMessageText.h"
#include "Spatialization/SpatialPreparationAnalysis.h"
#include "UiTheme.h"
#include "ResponsePlotFrame.h"
#include <algorithm>
#include <cmath>

namespace xtc
{
// Cached, peak-preserving time display. paint never visits raw coefficients.
class SpatialImpulsePreviewComponent final:public juce::Component
{
public:
    SpatialImpulsePreviewComponent()
    {
        setComponentID("renderer.fieldImpulse.plot");
        for(auto* label:{&title,&scope,&status})
        {addAndMakeVisible(label);label->setColour(juce::Label::textColourId,ui::textColour());label->setMinimumHorizontalScale(1.f);}
        title.setText(juce::String::fromUTF8("가상 공간 · FL"),juce::dontSendNotification);
        title.setComponentID("renderer.fieldImpulse.title");scope.setComponentID("renderer.fieldImpulse.scope");status.setComponentID("renderer.fieldImpulse.status");
        title.setFont(juce::FontOptions(ui::bodyFontSize,juce::Font::bold));
        scope.setJustificationType(juce::Justification::topLeft);status.setJustificationType(juce::Justification::topLeft);
        for(auto* button:{&left,&right})
        {addAndMakeVisible(button);button->setToggleState(true,juce::dontSendNotification);button->setColour(juce::ToggleButton::textColourId,ui::textColour());button->onClick=[this]{repaint();};}
        left.setButtonText(juce::String::fromUTF8("왼쪽 귀"));right.setButtonText(juce::String::fromUTF8("오른쪽 귀"));
        left.setComponentID("renderer.fieldImpulse.left");right.setComponentID("renderer.fieldImpulse.right");
        left.setColour(juce::ToggleButton::tickColourId,colours[0]);right.setColour(juce::ToggleButton::tickColourId,colours[1]);
        range.setComponentID("renderer.fieldImpulse.range");
        range.addItem(juce::String::fromUTF8("전체 시간"),1);range.addItem("0–50 ms",2);range.addItem("0–100 ms",3);range.addItem("0–250 ms",4);
        range.setSelectedId(1,juce::dontSendNotification);ui::styleComboBox(range);addAndMakeVisible(range);
        range.onChange=[this]{rebuild();repaint();};
        stage.setComponentID("renderer.fieldImpulse.stage");
        stage.addItem(juce::String::fromUTF8("가상 공간 · FL (XTC·출력 처리 전)"),1);
        stage.addItem(juce::String::fromUTF8("헤드폰 출력 예측 · FL (XTC·EQ 설정 반영)"),2);
        stage.setSelectedId(1,juce::dontSendNotification);ui::styleComboBox(stage);addAndMakeVisible(stage);
        stage.onChange=[this]
        {
            const bool endpoint=stage.getSelectedId()==2;
            title.setText(endpoint?juce::String::fromUTF8("헤드폰 출력 예측 · FL"):juce::String::fromUTF8("가상 공간 · FL"),juce::dontSendNotification);
            setData(nullptr);if(onStageChanged)onStageChanged(endpoint);
        };
        setTooltipText();
    }
    void setData(std::shared_ptr<const spatial::SpatialImpulsePreview> next)
    {
        if(data==next)return;data=std::move(next);
        scope.setText(data?data->scope:juce::String::fromUTF8("선택한 준비 단계의 FL → 양 귀 응답입니다."),juce::dontSendNotification);
        scope.setTooltip(scope.getText());rebuild();repaint();
    }
    void setStatus(const juce::String& text)
    {if(status.getText()!=text){status.setText(text,juce::dontSendNotification);status.setTooltip(text);}}
    std::function<void(bool endpoint)> onStageChanged;
    int getPreferredHeight()const noexcept{return 442;}
    void resized()override
    {
        auto a=getLocalBounds().reduced(14);title.setBounds(a.removeFromTop(28));stage.setBounds(a.removeFromTop(32));scope.setBounds(a.removeFromTop(62));
        auto row=a.removeFromTop(32);range.setBounds(row.removeFromRight(std::min(180,row.getWidth()/2)));
        left.setBounds(row.removeFromLeft(std::min(130,row.getWidth()/2)));right.setBounds(row.removeFromLeft(std::min(130,row.getWidth())));
        status.setBounds(a.removeFromBottom(42));const auto nextPlot=a.reduced(52,22).toFloat();
        if(plot!=nextPlot){plot=nextPlot;rebuild();}
    }
    void paint(juce::Graphics& g)override
    {
        g.setColour(ui::cardColour());g.fillRoundedRectangle(getLocalBounds().toFloat(),8);
        if(plot.isEmpty())return;
        frame.drawGrid(g);
        if(data&&*data)
        {
            juce::Graphics::ScopedSaveState clip(g);g.reduceClipRegion(plot.toNearestInt());
            for(size_t ear=0;ear<2;++ear)if((ear==0?left:right).getToggleState())
            {g.setColour(colours[ear]);g.strokePath(paths[ear],juce::PathStrokeType(ear==0?1.8f:1.25f));}
        }
        frame.drawLabels(g);g.setFont(juce::FontOptions(12.f));g.setColour(ui::textColour());
        g.drawText("dB",(int)plot.getX()-48,(int)plot.getY()-20,44,18,juce::Justification::right);
        g.drawText("ms",(int)plot.getRight()+4,(int)plot.getBottom()+5,28,18,juce::Justification::left);
        if(!data||!*data)
        {g.drawFittedText(data?spatial::spatialErrorText(data->error,"FL 응답을 표시할 수 없습니다."):juce::String::fromUTF8("표시할 적용 필터가 없습니다."),plot.toNearestInt(),juce::Justification::centred,3);return;}
    }
private:
    void setTooltipText()
    {
        range.setTooltip(juce::String::fromUTF8("같은 시간 원점과 같은 dB 척도로 양 귀를 표시합니다. dB = 20 log10 |임펄스 계수|, 1 = 0 dB. 귀별 정규화·에너지 적분이 아닙니다. 축소 시 구간 최대값을 보존하며 부호와 위상은 표시하지 않습니다."));
    }
    void rebuild()
    {
        paths={};endMs=100;maxDb=0;
        if(data&&*data)
        {
            const double full=data->samples*1000.0/data->sampleRate;
            endMs=std::min(full,range.getSelectedId()==2?50.0:range.getSelectedId()==3?100.0:range.getSelectedId()==4?250.0:full);
            endMs=std::max(1000.0/data->sampleRate,endMs);
            maxDb=std::max(0.0,std::ceil(data->maximumDb/10.0)*10.0);
        }
        frame.set(plot,{0.0,endMs},{maxDb-120.0,maxDb},ui::ResponsePlotFrame::XScale::linear);
        if(!data||!*data||plot.isEmpty())return;
        const size_t visible=std::min(data->samples,(size_t)std::ceil(endMs*data->sampleRate/1000.0));
        for(size_t ear=0;ear<2;++ear)
        {
            const auto& levels=data->peakDb[ear];size_t level=0,step=data->samplesPerBin;
            while(level+1<levels.size()&&visible/step>plot.getWidth()*2){++level;step*=2;}
            const auto& bins=levels[level];bool started=false;
            for(size_t n=0;n<bins.size()&&n*step<visible;++n)
            {
                const double milliseconds=std::min(visible-1,n*step)*1000.0/data->sampleRate;
                const float x=frame.x(milliseconds);
                const float y=frame.y(juce::jlimit(maxDb-120.0,maxDb,(double)bins[n]));
                if(!started){paths[ear].startNewSubPath(x,y);started=true;}else paths[ear].lineTo(x,y);
            }
        }
    }
    std::shared_ptr<const spatial::SpatialImpulsePreview> data;
    juce::Label title,scope,status;
    juce::ComboBox range,stage;
    juce::ToggleButton left,right;
    juce::Rectangle<float> plot;
    ui::ResponsePlotFrame frame;
    std::array<juce::Path,2> paths;
    const std::array<juce::Colour,2> colours{juce::Colour(0xff2877c7),juce::Colour(0xffdb742f)};
    double endMs=100,maxDb=0;
};
}
