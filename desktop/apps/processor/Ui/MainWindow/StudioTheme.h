// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "SparcLookAndFeel.h"

namespace xtc::ui
{
struct StudioTheme final : public SparcLookAndFeel
{
    bool dark = false;
    juce::Colour background() const { return bodyColour(); }
    juce::Colour rail() const { return cardColour(); }
    juce::Colour bar() const { return subtleColour(); }
    juce::Colour line() const { return borderColour(); }
    juce::Colour choice() const { return selectionColour(); }
    juce::Colour ink() const { return textColour(); }
    juce::Colour secondary() const { return mutedTextColour(); }
    juce::Colour focus() const { return signalColour(); }

    static juce::String family()
    {
        static const auto name=[]{
            const auto installed=juce::Font::findAllTypefaceNames();
            for(const auto* face:{"Pretendard","SUIT","Malgun Gothic"})
                if(installed.contains(face,true))return juce::String(face);
            return juce::String("Malgun Gothic");
        }();
        return name;
    }
    static juce::Font font(float size, const char* weight="Regular")
    {
        static const auto styles=juce::Font::findAllTypefaceStyles(family());
        if(styles.contains(weight,true))return juce::FontOptions(family(),weight,size);
        const bool bold=juce::String(weight)=="Bold"||juce::String(weight)=="SemiBold";
        return juce::FontOptions(family(),size,bold?juce::Font::bold:juce::Font::plain);
    }
    StudioTheme() { setDefaultSansSerifTypefaceName(family()); refreshColours(); }
    void refreshColours()
    {
        dark=studioDark;
        stylePopupLookAndFeel(*this);
        setColour(juce::Slider::thumbColourId,accentColour());
        setColour(juce::Slider::trackColourId,accentColour());
        setColour(juce::Slider::backgroundColourId,line());
        setColour(juce::Slider::textBoxOutlineColourId,line());
        setColour(juce::Slider::textBoxTextColourId,ink());
        setColour(juce::Slider::textBoxBackgroundColourId,rail());
        setColour(juce::ScrollBar::thumbColourId,metaColour().withAlpha(.40f));
        setColour(juce::ResizableWindow::backgroundColourId,background());
    }
    static void card(juce::Graphics& g,juce::Rectangle<int> bounds,const juce::String& label)
    {
        paintCard(g,bounds);
        g.setColour(textColour());g.setFont(font(15.5f,"SemiBold"));
        g.drawFittedText(label,bounds.reduced(18,10).removeFromTop(26),juce::Justification::centredLeft,1);
    }
    void drawToggleButton(juce::Graphics& g,juce::ToggleButton& b,bool over,bool down) override
    {
        const auto y=.5f*b.getHeight();
        const auto track=juce::Rectangle<float>(2,y-9,32,18);
        g.setColour((b.getToggleState()?accentColour():bar()).withAlpha(b.isEnabled()?1.f:.55f));
        g.fillRoundedRectangle(track,6);
        g.setColour(b.hasKeyboardFocus(true)?focus():over||down?strongBorderColour():line());
        g.drawRoundedRectangle(track,6,1);
        g.setColour(b.getToggleState()?juce::Colours::white:secondary());
        g.fillEllipse(b.getToggleState()?18.f:5.f,y-6,12,12);
        g.setColour(ink().withAlpha(b.isEnabled()?1.f:.5f));g.setFont(font(bodyFontSize));
        g.drawFittedText(b.getButtonText(),b.getLocalBounds().withTrimmedLeft(41),juce::Justification::centredLeft,1);
    }
    static bool active(juce::Button& b)
    { return b.getToggleState()||buttonRole(b)==ButtonRole::primary; }

    void drawButtonBackground(juce::Graphics& g,juce::Button& b,const juce::Colour&,bool over,bool down) override
    {
        auto box=b.getLocalBounds().toFloat().reduced(.5f);
        const bool flat=b.getComponentID().startsWith("listening.")||b.getComponentID().startsWith("project.toolbar.");
        if(flat&&!active(b)&&!over&&!down&&!b.hasKeyboardFocus(true))return;
        const auto fill=active(b)?(over||down?hoverColour():accentColour()):over||down?choice():rail();
        g.setColour(fill.withAlpha(b.isEnabled()?1.f:.5f));g.fillRoundedRectangle(box,6.f);
        g.setColour(b.hasKeyboardFocus(true)?focus():active(b)?fill:over?strongBorderColour():line());
        g.drawRoundedRectangle(box,6.f,1.f);
    }
    void drawButtonText(juce::Graphics& g,juce::TextButton& b,bool,bool) override
    {
        g.setFont(font(13.5f,active(b)?"SemiBold":"Medium"));
        g.setColour((active(b)?juce::Colours::white:buttonRole(b)==ButtonRole::danger?dangerColour():ink()).withAlpha(b.isEnabled()?1.f:.6f));
        auto bounds=b.getLocalBounds().reduced(3,0);
        if(b.getComponentID()=="workbench.mute")
        {
            const auto centre=b.getLocalBounds().toFloat().getCentre();
            const float x=centre.x,y=centre.y;
            juce::Path speaker;
            speaker.startNewSubPath(x-8,y-3);speaker.lineTo(x-5,y-3);speaker.lineTo(x-1,y-7);
            speaker.lineTo(x-1,y+7);speaker.lineTo(x-5,y+3);speaker.lineTo(x-8,y+3);speaker.closeSubPath();
            if(b.getToggleState()){
                speaker.startNewSubPath(x+3,y-3);speaker.lineTo(x+9,y+3);
                speaker.startNewSubPath(x+3,y+3);speaker.lineTo(x+9,y-3);
            }else for(float radius:{5.f,8.f})speaker.addCentredArc(x,y,radius,radius,0,.83f,2.31f,true);
            g.strokePath(speaker,juce::PathStrokeType(1.5f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded));
            return;
        }
        if(b.getComponentID().startsWith("listening.device."))
        {
            float x=std::max(3.f,bounds.getWidth()*.5f-29.f),y=b.getHeight()*.5f;
            if(b.getComponentID().endsWith("0"))
            {
                g.drawRoundedRectangle(x,y-8,12,16,2,1.3f);
                g.drawEllipse(x+3,y,6,6,1.2f);g.fillEllipse(x+5,y-5,2,2);
            }
            else
            {
                juce::Path arc;arc.addCentredArc(x+6,y,7,7,0,-1.58f,1.58f,true);
                g.strokePath(arc,juce::PathStrokeType(1.4f));
                for(float offset:{-1.f,10.f})g.drawRoundedRectangle(x+offset,y-1,3,7,1,1.4f);
            }
            bounds.removeFromLeft(20);
        }
        g.drawFittedText(b.getButtonText(),bounds,juce::Justification::centred,1);
    }

    void drawLinearSlider(juce::Graphics& g,int x,int y,int w,int h,float pos,float low,float high,
                          juce::Slider::SliderStyle style,juce::Slider& slider) override
    {
        if(style!=juce::Slider::LinearHorizontal)
            return SparcLookAndFeel::drawLinearSlider(g,x,y,w,h,pos,low,high,style,slider);
        const float cy=y+h*.5f;
        g.setColour(strongBorderColour());g.fillRoundedRectangle(float(x),cy-2,float(w),4,2);
        g.setColour(slider.isEnabled()?accentColour():metaColour());
        if(pos>x)g.fillRoundedRectangle(float(x),cy-2,pos-x,4,2);
        g.fillEllipse(pos-6,cy-6,12,12);
        if(slider.hasKeyboardFocus(false)){g.setColour(focus());g.drawEllipse(pos-8,cy-8,16,16,1);}
    }
};
}
