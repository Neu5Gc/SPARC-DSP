// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "UiTheme.h"
#include <array>
namespace xtc::studio
{
using Box=juce::Rectangle<int>;
inline juce::String tr(const char* s){return juce::String::fromUTF8(s);}
inline void text(juce::Graphics& g,const juce::String& t,Box box,float size=ui::bodyFontSize,bool bold=false,
                 juce::Justification alignment=juce::Justification::centredLeft)
{
    g.setColour(bold?ui::textColour():ui::mutedTextColour());
    g.setFont(juce::FontOptions(juce::jlimit(ui::captionFontSize,bold?22.f:15.5f,size),bold?juce::Font::bold:juce::Font::plain));
    g.drawFittedText(t,box,alignment,1,.8f);
}
inline void card(juce::Graphics& g,Box box,const juce::String& title={})
{
    ui::paintCard(g,box);
    if(title.isNotEmpty())text(g,title,box.reduced(20,12).removeFromTop(30),18,true);
}
class Button final:public juce::TextButton
{
public:
    explicit Button(const char* name="",bool accent=false):juce::TextButton(tr(name)),primary(accent){if(primary)ui::stylePrimaryButton(*this);}
    bool primary;
    void paintButton(juce::Graphics& g,bool over,bool down) override
    {
        juce::TextButton::paintButton(g,over,down);
    }
};
class Fold final:public juce::TextButton
{
public:
    explicit Fold(const char* title):juce::TextButton(tr(title)){setClickingTogglesState(true);}
    void paintButton(juce::Graphics& g,bool over,bool) override
    {
        auto box=getLocalBounds();card(g,box);box.reduce(18,0);
        studio::text(g,getButtonText(),box,17,true);
        const int x=box.getRight()-8,y=box.getCentreY(),dy=getToggleState()?-3:3;
        g.setColour(over||hasKeyboardFocus(true)?ui::signalColour():ui::mutedTextColour());
        g.drawLine(float(x-5),float(y-dy),float(x),float(y+dy),1.6f);
        g.drawLine(float(x),float(y+dy),float(x+5),float(y-dy),1.6f);
    }
};
inline void steps(juce::Graphics& g,Box box,int step,std::array<const char*,3> names)
{
    card(g,box);box.reduce(18,0);
    const int w=box.getWidth()/3,y=box.getCentreY();
    for(int i=0;i<3;++i)
    {
        const int x=box.getX()+w*i+std::max(0,(w-140)/2);
        if(i<2&&w>160){g.setColour(ui::borderColour());g.drawHorizontalLine(y,float(x+136),float(x+w-16));}
        g.setColour(i<step?ui::accentColour():ui::subtleColour());g.fillEllipse(float(x),float(y-13),26,26);
        g.setColour(i<step?juce::Colours::white:ui::mutedTextColour());g.setFont(15.f);
        g.drawText(juce::String(i+1),x,y-13,26,26,juce::Justification::centred);
        text(g,tr(names[(size_t)i]),{x+34,y-15,juce::jmin(w-36,115),30},15,i<step);
    }
}
// A second view of existing capture controls. Changes always pass through
// the original owner so validation, busy locks and persistence stay intact.
class SweepSettings final:public juce::Component
{
    std::array<juce::Slider,2> edits;
    std::array<juce::Component::SafePointer<juce::Slider>,2> sources;
public:
    bool band=false;
    void bind(juce::Slider& seconds,juce::Slider& gain,bool frequency=false)
    {
        band=frequency;sources[0]=&seconds;sources[1]=&gain;
        for(size_t i=0;i<2;++i)
        {
            auto& control=edits[i];addAndMakeVisible(control);
            control.setRange(sources[i]->getMinimum(),sources[i]->getMaximum(),sources[i]->getInterval());
            control.setTextBoxStyle(juce::Slider::TextBoxRight,false,78,40);
            control.setTextValueSuffix(sources[i]->getTextValueSuffix());
            control.setScrollWheelEnabled(false);
            control.onValueChange=[this,i]{
                if(auto* owner=sources[i].getComponent();owner&&owner->isEnabled())
                    owner->setValue(edits[i].getValue(),juce::sendNotificationSync);
            };
        }
        sync();
    }
    void sync()
    {
        for(size_t i=0;i<2;++i)if(auto* owner=sources[i].getComponent())
        {
            edits[i].setEnabled(owner->isEnabled());
            if(!edits[i].isMouseButtonDown())edits[i].setValue(owner->getValue(),juce::dontSendNotification);
        }
    }
    void paint(juce::Graphics& g) override
    {
        text(g,tr(band?"시작 Hz":"스윕 길이"),{0,0,78,40});text(g,tr(band?"종료 Hz":"출력 레벨"),{0,44,78,40});
    }
    void resized() override
    {
        for(int i=0;i<2;++i)edits[i].setBounds(76,i*44,std::max(0,getWidth()-76),40);
    }
};
class ChannelChoice final:public juce::ComboBox
{
    juce::Component::SafePointer<juce::ComboBox> source;
public:
    void bind(juce::ComboBox& owner)
    {
        source=&owner;
        setScrollWheelEnabled(false);
        setTextWhenNothingSelected(tr("물리 입력 선택"));
        setTextWhenNoChoicesAvailable(tr("사용할 입력 없음"));
        onChange=[this]{
            if(source&&source->isEnabled()&&getSelectedId()>0)source->setSelectedId(getSelectedId(),juce::sendNotificationSync);
            sync();
        };
        sync();
    }
    void sync()
    {
        if(!source)return;
        bool changed=getNumItems()!=source->getNumItems();
        for(int i=0;!changed&&i<getNumItems();++i)
            changed=getItemText(i)!=source->getItemText(i)||getItemId(i)!=source->getItemId(i);
        if(changed)
        {
            clear(juce::dontSendNotification);
            for(int i=0;i<source->getNumItems();++i)addItem(source->getItemText(i),source->getItemId(i));
        }
        setSelectedId(source->getSelectedId(),juce::dontSendNotification);
        setEnabled(source->isEnabled());
    }
};
// The microphone and meter cards share a baseline. Narrow status messages
// need three lines even when the microphone has no separate diagnostics.
struct SetupCards
{
    SetupCards(int cardWidth, int microphoneHeight)
        : height(microphoneHeight + (cardWidth < 400 ? 418 : 392)) {}
    const int height;
    int bottom() const { return 72 + height; }
    int actionY() const { return bottom() - 18 - ui::controlHeight; }
    int settingsY() const { return actionY() - 16 - 84; }
    Box statusBounds(int x, int width) const { return {x, 207, width, settingsY() - 207}; }
};

class Meters final:public juce::Component
{
    std::array<float,2> db{-160,-160},peak{-160,-160};
public:
    bool mono=false;
    void update(float left,float right)
    {
        db={left,right};
        for(size_t i=0;i<2;++i)peak[i]=std::max(peak[i],db[i]);
        repaint();
    }
    void reset(){peak={-160,-160};repaint();}
    void paint(juce::Graphics& g) override
    {
        const int width=std::max(1,getWidth()-125);
        for(int i=0;i<(mono?1:2);++i)
        {
            const int y=mono?22:8+i*34;
            text(g,mono?"M":i?"R":"L",{0,y,24,20},14,true);
            for(int x=0;x<width-3;x+=6)
            {
                const float level=60.f*x/width-60.f;
                g.setColour(level>db[i]?ui::borderColour():level>=-3?ui::dangerColour():level>=-18?ui::warningColour():ui::okColour());
                g.fillRoundedRectangle(float(x+24),float(y+3),4,14,1);
            }
            if(peak[i]>-60){g.setColour(ui::signalColour());g.fillRect(24+int(width*juce::jlimit(0.f,1.f,1+peak[i]/60)),y,2,20);}
            text(g,db[i]<=-150?tr("대기"):juce::String(db[i],1)+" dBFS",{width+28,y,94,20},14,false,juce::Justification::centredRight);
        }
        for(int n:{-60,-36,-18,-6,0})text(g,juce::String(n),{8+width*(60+n)/60,66,32,20},13.5f,false,juce::Justification::centred);
    }
};
}
