#pragma once

#include "JuceIncludes.h"

#include <functional>
#include <vector>

namespace xtc
{
class BandSliderComponent : public juce::Component
{
public:
    BandSliderComponent();

    void configureBands (const std::vector<double>& centreFrequenciesHz,
                         const std::vector<double>& valuesDb,
                         double minimumDb,
                         double maximumDb,
                         double stepDb,
                         double resetValueDb);
    void setValues (const std::vector<double>& valuesDb);
    std::vector<double> getValues() const;

    std::function<void(size_t, double)> onBandChanged;

    int getPreferredWidth() const;
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    static juce::String formatFrequency (double hz);

    juce::OwnedArray<juce::Slider> sliders;
    juce::OwnedArray<juce::Label> labels;
    std::vector<double> centreFrequenciesHz;
    bool suppressCallbacks = false;
};
} // namespace xtc
