// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"
#include <array>
namespace xtc::studio
{
using Box=juce::Rectangle<int>;
inline juce::String tr(const char* s){return juce::String::fromUTF8(s);}
inline void text(juce::Graphics& g,const juce::String& t,Box box,float size=15.f,bool bold=false,
                 juce::Justification alignment=juce::Justification::centredLeft)
{
    g.setColour(juce::Colour(bold?0xff232323:0xff515151));
    g.setFont(juce::FontOptions(size,bold?juce::Font::bold:juce::Font::plain));
    g.drawFittedText(t,box,alignment,1,.8f);
}
inline void card(juce::Graphics& g,Box box,const juce::String& title={})
{
    auto r=box.toFloat().reduced(1);
    g.setColour(juce::Colour(0xfffdfdfd));g.fillRoundedRectangle(r,9);
    g.setColour(juce::Colour(0xffdfdfdf));g.drawRoundedRectangle(r,9,1);
    if(title.isNotEmpty())text(g,title,box.reduced(20,12).removeFromTop(30),18,true);
}
class Button final:public juce::TextButton
{
public:
    explicit Button(const char* name="",bool accent=false):juce::TextButton(tr(name)),primary(accent){}
    bool primary;
    void paintButton(juce::Graphics& g,bool over,bool down) override
    {
        const bool active=primary||getToggleState();
        auto r=getLocalBounds().toFloat().reduced(.5f);
        g.setColour(juce::Colour(active?(down?0xff4653ce:over?0xff6573ff:0xff5865f2):over?0xffdddddd:0xffeeeeee).withAlpha(isEnabled()?1.f:.45f));
        g.fillRoundedRectangle(r,6);
        if(hasKeyboardFocus(true)){g.setColour(juce::Colour(0xff5865f2));g.drawRoundedRectangle(r,6,1);}
        g.setColour(juce::Colour(active?0xfff3f6ff:0xff252525).withAlpha(isEnabled()?1.f:.55f));
        g.setFont(juce::FontOptions(15.f,juce::Font::bold));
        g.drawFittedText(getButtonText(),getLocalBounds().reduced(5,0),juce::Justification::centred,1,.75f);
    }
};
class Fold final:public juce::TextButton
{
public:
    explicit Fold(const char* title):juce::TextButton(tr(title)){setClickingTogglesState(true);}
    void paintButton(juce::Graphics& g,bool over,bool) override
    {
        auto box=getLocalBounds();card(g,box);box.reduce(18,0);
        studio::text(g,getButtonText(),box,16,true);
        const int x=box.getRight()-8,y=box.getCentreY(),dy=getToggleState()?-3:3;
        g.setColour(juce::Colour(over||hasKeyboardFocus(true)?0xff5865f2:0xff555555));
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
        if(i<2&&w>160){g.setColour(juce::Colour(0xffcccccc));g.drawHorizontalLine(y,float(x+136),float(x+w-16));}
        g.setColour(juce::Colour(i<step?0xff5865f2:0xffe5e5e5));g.fillEllipse(float(x),float(y-13),26,26);
        g.setColour(juce::Colour(i<step?0xfff3f6ff:0xff555555));g.setFont(15.f);
        g.drawText(juce::String(i+1),x,y-13,26,26,juce::Justification::centred);
        text(g,tr(names[(size_t)i]),{x+34,y-15,juce::jmin(w-36,115),30},15,i<step);
    }
}
class Meters final:public juce::Component
{
    std::array<float,2> db{-160,-160},peak{-160,-160};
public:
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
        for(int i=0;i<2;++i)
        {
            const int y=8+i*34;
            text(g,i?"R":"L",{0,y,24,20},14,true);
            for(int x=0;x<width-3;x+=6)
            {
                const float level=60.f*x/width-60.f;
                g.setColour(juce::Colour(level>db[i]?0xffe1e1e1:level>=-3?0xffed5959:level>=-18?0xffe8ae37:0xff2fb886));
                g.fillRoundedRectangle(float(x+24),float(y+3),4,14,1);
            }
            if(peak[i]>-60){g.setColour(juce::Colour(0xff329adb));g.fillRect(24+int(width*juce::jlimit(0.f,1.f,1+peak[i]/60)),y,2,20);}
            text(g,db[i]<=-150?tr("대기"):juce::String(db[i],1)+" dBFS",{width+28,y,94,20},14,false,juce::Justification::centredRight);
        }
        for(int n:{-60,-36,-18,-6,0})text(g,juce::String(n),{8+width*(60+n)/60,66,32,20},12,false,juce::Justification::centred);
    }
};
}
