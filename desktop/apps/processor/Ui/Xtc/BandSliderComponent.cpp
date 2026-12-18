#include "BandSliderComponent.h"

#include "UiTheme.h"

namespace xtc
{
BandSliderComponent::BandSliderComponent() = default;

void BandSliderComponent::configureBands (const std::vector<double>& newCentreFrequenciesHz,
                                          const std::vector<double>& valuesDb,
                                          double minimumDb,
                                          double maximumDb,
                                          double stepDb,
                                          double resetValueDb)
{
    centreFrequenciesHz = newCentreFrequenciesHz;
    sliders.clear (true);
    labels.clear (true);

    for (size_t index = 0; index < centreFrequenciesHz.size(); ++index)
    {
        auto* slider = sliders.add (new juce::Slider (juce::Slider::LinearVertical, juce::Slider::TextBoxBelow));
        slider->setRange (minimumDb, maximumDb, stepDb);
        slider->setDoubleClickReturnValue (true, resetValueDb);
        slider->setTextValueSuffix (" dB");
        slider->setColour (juce::Slider::thumbColourId, juce::Colour (0xffc26d32));
        slider->setColour (juce::Slider::trackColourId, ui::accentColour());
        ui::styleSliderTextBox (*slider);
        slider->onValueChange = [this, index, slider]
        {
            if (! suppressCallbacks && onBandChanged != nullptr)
                onBandChanged (index, slider->getValue());
        };
        addAndMakeVisible (slider);

        auto* label = labels.add (new juce::Label());
        label->setJustificationType (juce::Justification::centred);
        label->setText (formatFrequency (centreFrequenciesHz[index]), juce::dontSendNotification);
        label->setColour (juce::Label::textColourId, ui::textColour());
        addAndMakeVisible (label);
    }

    setValues (valuesDb);
}

void BandSliderComponent::setValues (const std::vector<double>& valuesDb)
{
    const juce::ScopedValueSetter<bool> setter (suppressCallbacks, true);

    for (size_t index = 0; index < valuesDb.size() && index < (size_t) sliders.size(); ++index)
        sliders[(int) index]->setValue (valuesDb[index], juce::dontSendNotification);
}

std::vector<double> BandSliderComponent::getValues() const
{
    std::vector<double> values;
    values.reserve ((size_t) sliders.size());

    for (const auto* slider : sliders)
        values.push_back (slider->getValue());

    return values;
}

int BandSliderComponent::getPreferredWidth() const
{
    return juce::jmax (640, sliders.size() * 56);
}

void BandSliderComponent::resized()
{
    auto bounds = getLocalBounds().reduced (8);
    constexpr int columnWidth = 56;
    constexpr int labelHeight = 20;

    for (int index = 0; index < sliders.size(); ++index)
    {
        auto column = bounds.removeFromLeft (columnWidth);
        labels[index]->setBounds (column.removeFromTop (labelHeight));
        sliders[index]->setBounds (column.reduced (4, 0));
    }
}

void BandSliderComponent::paint (juce::Graphics& graphics)
{
    graphics.fillAll (juce::Colours::transparentBlack);
    graphics.setColour (ui::accentColour().withAlpha (0.12f));

    const auto plotBounds = getLocalBounds().reduced (12, 28);
    const auto bandHeight = plotBounds.getHeight() - 24;

    for (int division = 0; division <= 8; ++division)
    {
        const auto y = juce::jmap (division / 8.0f,
                                   (float) (plotBounds.getY() + 8),
                                   (float) (plotBounds.getY() + bandHeight));
        graphics.drawHorizontalLine ((int) y, (float) plotBounds.getX(), (float) plotBounds.getRight());
    }
}

juce::String BandSliderComponent::formatFrequency (double hz)
{
    if (hz >= 1000.0)
        return juce::String (hz / 1000.0, hz >= 10000.0 ? 0 : 1) + "k";

    return juce::String (hz, hz >= 100.0 ? 0 : 1);
}
} // namespace xtc
