#pragma once

#include "JuceIncludes.h"
#include "UiTheme.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadBrirBuilder.h"

#include <functional>

namespace xtc
{
class SharedHrirSettingsComponent final : public juce::Component
{
public:
    using ChangedCallback = std::function<void(shared_dummy_head::Settings)>;

    SharedHrirSettingsComponent (shared_dummy_head::Settings initialSettings,
                                 ChangedCallback onChanged);

    void resized() override;

private:
    void pushSettingsFromControls();
    void refreshTimingLabels();

    shared_dummy_head::Settings currentSettings;
    ChangedCallback changedCallback;
    bool suppressCallbacks = false;
    bool contralateralFollowsIpsilateral = true;

    juce::Label descriptionLabel;
    juce::Label symmetrizeLabel;
    juce::ComboBox symmetrizeBox;
    juce::Label elevationAngleLabel;
    juce::ComboBox elevationAngleBox;
    juce::Label ipsilateralAngleLabel;
    juce::Slider ipsilateralAngleSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label contralateralAngleLabel;
    juce::Slider contralateralAngleSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label itdOffsetLabel;
    juce::Slider itdOffsetSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label itdOriginalLabel;
    juce::Label itdAdjustedLabel;
};
} // namespace xtc
