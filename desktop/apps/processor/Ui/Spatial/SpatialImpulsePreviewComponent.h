#pragma once
#include "JuceIncludes.h"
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
        auto menu=[this](juce::ComboBox& box,const char* id,std::initializer_list<const char*> names)
        {
            addAndMakeVisible(box);box.setComponentID(id);ui::styleComboBox(box);
            int i=0;for(auto* name:names)box.addItem(juce::String::fromUTF8(name),++i);
            box.setSelectedId(1,juce::dontSendNotification);
            box.onChange=[this]{rebuild();repaint();};
        };
        menu(view,"renderer.impulse.view",{"임펄스","ETC","크기 응답","그룹 딜레이","감쇠 · EDC"});
        menu(source,"renderer.impulse.source",{"양귀 파워","왼쪽 귀","오른쪽 귀","실측 ORIR","모델 Omni 압력 추정"});
        menu(smoothing,"renderer.impulse.smoothing",{"무스무딩","1/12 oct","1/6 oct","1/3 oct","ERB"});
        addAndMakeVisible(details);details.setJustificationType(juce::Justification::topLeft);
        details.setColour(juce::Label::textColourId,ui::textColour());
        details.setMinimumHorizontalScale(1.f);
        setTooltipText();rebuild();
    }
    void allowEndpoint(bool enabled)
    {
        stage.setItemEnabled(2,enabled);
        if(!enabled&&stage.getSelectedId()==2)
        {
            stage.setSelectedId(1,juce::dontSendNotification);
            title.setText(juce::String::fromUTF8("가상 공간 · FL"),juce::dontSendNotification);
        }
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
    int getPreferredHeight()const noexcept{return 540;}
    void resized()override
    {
        auto a=getLocalBounds().reduced(14);title.setBounds(a.removeFromTop(28));stage.setBounds(a.removeFromTop(32));scope.setBounds(a.removeFromTop(62));
        auto tools=a.removeFromTop(34);view.setBounds(tools.removeFromLeft(tools.getWidth()*2/5));source.setBounds(tools);
        auto row=a.removeFromTop(32);smoothing.setBounds(row);range.setBounds(row.removeFromRight(std::min(180,row.getWidth()/2)));
        left.setBounds(row.removeFromLeft(std::min(130,row.getWidth()/2)));right.setBounds(row.removeFromLeft(std::min(130,row.getWidth())));
        details.setBounds(a.removeFromTop(64));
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
            if(view.getSelectedId()==2)
            {
                g.setColour(ui::textColour().withAlpha(.55f));
                const auto x=frame.x(20),y=frame.y(-30);
                g.drawHorizontalLine(int(y),plot.getX(),plot.getRight());
                g.drawVerticalLine(int(x),plot.getY(),plot.getBottom());
                g.fillEllipse(x-4,y-4,8,8);
                if(strongestMs>0)
                {
                    g.setColour(colours[1]);
                    g.fillEllipse(frame.x(strongestMs)-4,frame.y(strongestDb)-4,8,8);
                }
            }
            for(size_t ear=0;ear<2;++ear)if(view.getSelectedId()!=1?ear==0:(ear==0?left:right).getToggleState())
            {g.setColour(colours[ear]);g.strokePath(paths[ear],juce::PathStrokeType(ear==0?1.8f:1.25f));}
        }
        frame.drawLabels(g);g.setFont(juce::FontOptions(15.f));g.setColour(ui::textColour());
        g.drawText(view.getSelectedId()==4?"ms":"dB",(int)plot.getX()-48,(int)plot.getY()-20,44,18,juce::Justification::right);
        g.drawText(frequency()?"Hz":"ms",(int)plot.getRight()+4,(int)plot.getBottom()+5,28,18,juce::Justification::left);
        if(!data||!*data)
        {g.drawFittedText(data?data->error:juce::String::fromUTF8("표시할 적용 필터가 없습니다."),plot.toNearestInt(),juce::Justification::centred,3);return;}
    }
private:
    void setTooltipText()
    {
        range.setTooltip(juce::String::fromUTF8("같은 시간 원점과 같은 dB 척도로 양 귀를 표시합니다. dB = 20 log10 |임펄스 계수|, 1 = 0 dB. 귀별 정규화·에너지 적분이 아닙니다. 축소 시 구간 최대값을 보존하며 부호와 위상은 표시하지 않습니다."));
    }
    bool frequency() const {return view.getSelectedId()==3||view.getSelectedId()==4;}
    void describe(const juce::String& text)
    {
        details.setText(text,juce::dontSendNotification);details.setTooltip(text);
    }
    void analysis()
    {
        const int id=view.getSelectedId();
        const bool freq=frequency();
        source.setItemEnabled(1,!freq);
        if(freq&&source.getSelectedId()==1)source.setSelectedId(2,juce::dontSendNotification);
        source.setItemEnabled(4,data&&!data->orir.etc.empty());
        source.setItemEnabled(5,data&&!data->model.etc.empty());
        strongestMs=0;
        frame.set(plot,{0.,100.},{-90.,0.},ui::ResponsePlotFrame::XScale::linear);
        if(!data||!*data)return;
        const int index=source.getSelectedId();
        const auto& m=index==1?data->binaural:index==4?data->orir:index==5?data->model:data->earMetrics[index==3?1:0];
        if(m.etc.empty())
        {
            describe(juce::String::fromUTF8("이 단계에 선택한 분석 자료가 없습니다. 다른 출처를 선택하거나 공간을 다시 준비하세요."));return;
        }
        const auto& values=id==2?m.etc:id==3?m.magnitude[size_t(smoothing.getSelectedId()-1)]:id==4?m.delay:m.edc;
        const auto origin=id==2?m.arrivalMs:0.;
        const double full=std::max(id==2?21.:1.,m.windowMs-origin);
        endMs=std::min(full,range.getSelectedId()==2?50.:range.getSelectedId()==3?100.:range.getSelectedId()==4?250.:full);
        double lo=-90,hi=0;
        juce::String note=index==5?juce::String::fromUTF8("모델 방향별 압력 합 · HRTF/Omni EQ/실측 꼬리 전"):index==4?
            juce::String::fromUTF8("FL 실측 원본 ORIR · 공간 처리 전"):source.getText();
        if(freq)
        {
            lo=id==4?-5.:-100.;hi=id==4?5.:10.;
            for(float v:values)if(std::isfinite(v)){lo=std::min(lo,5*std::floor(v/5.));hi=std::max(hi,5*std::ceil(v/5.));}
            note+=juce::String::fromUTF8(" · 사각창 0–")+juce::String(m.windowMs,2)+" ms";
            if(id==4)note+=juce::String::fromUTF8(" · 원점 지연 포함, 영점 제외");
            frame.set(plot,{20.,20000.},{lo,hi},ui::ResponsePlotFrame::XScale::frequency);
        }
        else
        {
            frame.set(plot,{0.,endMs},{lo,hi},ui::ResponsePlotFrame::XScale::linear);
            if(id==2)
            {
                note+=juce::String::fromUTF8(" · 최대 피크 기준 −30 dB @ 20 ms · 1–20 ms ")+juce::String(m.reflections)
                     +juce::String::fromUTF8("개 (")+juce::String(m.reflections/19.,2)+juce::String::fromUTF8("개/ms)");
                strongestMs=m.strongestMs;strongestDb=m.strongestDb;
                if(m.strongestMs>0)note+=juce::String::fromUTF8(" · 최강 ")+juce::String(strongestMs,2)+" ms / "+juce::String(strongestDb,1)+" dB";
            }
            else
            {
                auto seconds=[](double t){return t>0?juce::String(t,3)+" s":juce::String("N/A");};
                note+=" · EDT "+seconds(m.edt)+" · T20 "+seconds(m.t20)+" · T30 "+seconds(m.t30);
            }
        }
        describe(note);
        bool drawing=false;
        for(size_t k=0;k<values.size();++k)
        {
            const double x=freq?m.hz[k]:k*m.stride/48.-origin;
            if(!freq&&x>endMs)break;
            if(!std::isfinite(values[k])){drawing=false;continue;}
            // A peak bucket containing time zero can start before zero.
            if(id==2&&x<0&&x+m.stride/48.<=0)continue;
            const auto px=frame.x(std::max(0.,x)),py=frame.y(values[k]);
            if(!drawing)paths[0].startNewSubPath(px,py);else paths[0].lineTo(px,py);
            drawing=true;
        }
    }
    void rebuild()
    {
        paths={};endMs=100;maxDb=0;
        const bool raw=view.getSelectedId()==1;
        left.setVisible(raw);right.setVisible(raw);range.setVisible(!frequency());
        smoothing.setVisible(view.getSelectedId()==3);source.setVisible(!raw);
        describe({});
        if(!raw){analysis();return;}
        describe(juce::String::fromUTF8("공통 절대 레벨 · 시간 구간별 최대 계수 · 1 = 0 dB"));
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
    double strongestMs=0,strongestDb=0;
    juce::Label details;
    juce::ComboBox range,stage,view,source,smoothing;
    juce::ToggleButton left,right;
    juce::Rectangle<float> plot;
    ui::ResponsePlotFrame frame;
    std::array<juce::Path,2> paths;
    const std::array<juce::Colour,2> colours{juce::Colour(0xff2877c7),juce::Colour(0xffdb742f)};
    double endMs=100,maxDb=0;
};
}
