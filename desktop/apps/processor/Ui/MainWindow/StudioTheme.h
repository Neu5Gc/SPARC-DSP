// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"
#include <array>

namespace xtc::ui
{
struct StudioTheme final : juce::LookAndFeel_V4
{
    bool dark = true;
    juce::Colour background() const { return juce::Colour(dark ? 0xff313338 : 0xffffffff); }
    juce::Colour rail() const { return juce::Colour(dark ? 0xff2b2d31 : 0xfff2f3f5); }
    juce::Colour bar() const { return juce::Colour(dark ? 0xff1e1f22 : 0xffe3e5e8); }
    juce::Colour line() const { return juce::Colour(dark ? 0xff3f4147 : 0xffe3e5e8); }
    juce::Colour choice() const { return juce::Colour(dark ? 0xff404249 : 0xffdfe1e5); }
    juce::Colour ink() const { return juce::Colour(dark ? 0xfff2f3f5 : 0xff060607); }
    juce::Colour secondary() const { return juce::Colour(dark ? 0xffb5bac1 : 0xff4e5058); }
    juce::Colour focus() const { return juce::Colour(dark ? 0xff38bdf8 : 0xff0284c7); }

    // Neutral surfaces use the same contrast ramp as the host's EditorPalette.
    static void card(juce::Graphics& g,juce::Rectangle<int> bounds,const juce::String& label)
    {
        auto rect=bounds.toFloat().reduced(1.f);
        g.setColour(juce::Colour(0xfffafafa));g.fillRoundedRectangle(rect,9.f);
        g.setColour(juce::Colour(0xffdedede));g.drawRoundedRectangle(rect,9.f,1.f);
        g.setColour(juce::Colour(0xff202020));g.setFont(juce::FontOptions(17.f,juce::Font::bold));
        g.drawFittedText(label,bounds.reduced(17,10).removeFromTop(26),juce::Justification::centredLeft,1);
    }
    StudioTheme() { setDefaultSansSerifTypefaceName("Malgun Gothic"); }
    void drawButtonBackground(juce::Graphics& g,juce::Button& b,const juce::Colour&,bool over,bool down) override
    {
        auto box=b.getLocalBounds().toFloat().reduced(1.f);
        if(b.getComponentID().startsWith("project.toolbar.")&&!over&&!down&&!b.hasKeyboardFocus(true))return;
        g.setColour(b.getToggleState()?juce::Colour(0xff5865f2):over||down?choice():background());
        g.fillRoundedRectangle(box,6.f);
        if(b.hasKeyboardFocus(true)){g.setColour(focus());g.drawRoundedRectangle(box,6.f,2.f);}
    }
    void drawButtonText(juce::Graphics& g,juce::TextButton& b,bool,bool) override
    {
        g.setFont(juce::FontOptions(14.f,juce::Font::bold));
        g.setColour((b.getToggleState()?juce::Colours::white:ink()).withAlpha(b.isEnabled()?1.f:.65f));
        g.drawFittedText(b.getButtonText(),b.getLocalBounds().reduced(4,0),juce::Justification::centred,1);
    }
};

// Shared editors paint opaque light neutrals directly, bypassing LookAndFeel.
// Adapt only the legacy surfaces. Keep coloured curves and meter values intact.
class EditorPalette final : public juce::ImageEffectFilter
{
public:
    explicit EditorPalette(const StudioTheme& theme)
    {
        const auto ramp=[this](int lo,int hi,juce::Colour a,juce::Colour b)
        {
            for(int i=lo;i<=hi;++i)
                colours[(size_t)i]=a.interpolatedWith(b,float(i-lo)/float(hi-lo));
        };
        ramp(0,36,theme.ink(),theme.ink());
        ramp(36,91,theme.ink(),theme.secondary());
        ramp(91,139,theme.secondary(),juce::Colour(0xff62656e));
        ramp(139,231,juce::Colour(0xff62656e),theme.choice());
        ramp(231,247,theme.choice(),theme.background());
        ramp(247,255,theme.background(),theme.rail());
    }
    void applyEffect(juce::Image& image,juce::Graphics& g,float,float alpha) override
    {
        {
            juce::Image::BitmapData pixels(image,juce::Image::BitmapData::readWrite);
            for(int y=0;y<pixels.height;++y)
            {
                auto* p=pixels.getLinePointer(y);
                for(int x=0;x<pixels.width;++x,p+=pixels.pixelStride)
                {
                    if(pixels.pixelStride==4 && p[juce::PixelARGB::indexA]!=255)
                    {
                        const auto colour=pixels.getPixelColour(x,y);
                        if(colour.getSaturation()<.06f)
                            pixels.setPixelColour(x,y,colours[colour.getGreen()].withAlpha(colour.getAlpha()));
                        continue;
                    }
                    const auto value=p[juce::PixelRGB::indexG];
                    if(std::abs(value-p[juce::PixelRGB::indexB])>8 || std::abs(value-p[juce::PixelRGB::indexR])>8)continue;
                    const auto c=colours[value];
                    p[juce::PixelRGB::indexR]=c.getRed();
                    p[juce::PixelRGB::indexG]=c.getGreen();
                    p[juce::PixelRGB::indexB]=c.getBlue();
                }
            }
        }
        g.setOpacity(alpha);
        g.drawImageAt(image,0,0);
    }
private:
    std::array<juce::Colour,256> colours;
};
}
