#pragma once

#include "JuceIncludes.h"
#if JUCE_ASIO
 #include "AsioLogoData.h"
#endif

namespace xtc::ui
{
// Shared by every SPARC device chooser. No device queries or file access.
class AsioAttributionComponent final : public juce::Component
{
public:
    static constexpr int preferredHeight = JUCE_ASIO ? 96 : 0;
    static constexpr const char* attribution =
        "ASIO is a registered trademark of Steinberg Media Technologies GmbH.";

    AsioAttributionComponent()
    {
       #if JUCE_ASIO
        logo = juce::ImageCache::getFromMemory (asio_artwork::png, sizeof (asio_artwork::png));
        setTitle (juce::String::fromUTF8 ("ASIO\xc2\xae compatibility"));
        setDescription (attribution);
        setComponentID ("asio-attribution");
        setInterceptsMouseClicks (false, false);
       #else
        setVisible (false);
       #endif
    }

    void paint (juce::Graphics& g) override
    {
       #if JUCE_ASIO
        g.setColour (juce::Colour (0xff20242a));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
        auto area = getLocalBounds().reduced (8);
        const auto logoArea = area.removeFromLeft (96);
        g.drawImageWithin (logo, logoArea.getX(), logoArea.getY(),
                           logoArea.getWidth(), logoArea.getHeight(),
                           juce::RectanglePlacement::centred);
        area.removeFromLeft (10);
        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
        g.drawText (juce::String::fromUTF8 ("ASIO\xc2\xae"), area.removeFromTop (20),
                    juce::Justification::centredLeft);
        g.setFont (juce::FontOptions (13.0f));
        g.drawFittedText (attribution, area, juce::Justification::centredLeft, 4, 1.0f);
       #else
        juce::ignoreUnused (g);
       #endif
    }

private:
    juce::Image logo;
};
}
