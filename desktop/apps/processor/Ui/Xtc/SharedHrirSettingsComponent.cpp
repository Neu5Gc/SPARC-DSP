#include "SharedHrirSettingsComponent.h"

#include <cmath>

namespace xtc
{
SharedHrirSettingsComponent::SharedHrirSettingsComponent (shared_dummy_head::Settings initialSettings,
                                                          ChangedCallback onChanged)
    : currentSettings (initialSettings),
      changedCallback (std::move (onChanged))
{
    currentSettings.sanitise();
    contralateralFollowsIpsilateral = currentSettings.contralateralAngleDeg == currentSettings.ipsilateralAngleDeg;

    descriptionLabel.setText (juce::String::fromUTF8("내장 Shared Dummy Head의 공통 HRIR 설정입니다. 변경은 자동 반영되며 XTC 생성에 쓰는 합성 4채널 응답을 다시 준비합니다."),
                              juce::dontSendNotification);
    descriptionLabel.setJustificationType (juce::Justification::topLeft);
    descriptionLabel.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.78f));
    itdOriginalLabel.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.78f));
    itdAdjustedLabel.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.78f));
    itdOriginalLabel.setJustificationType (juce::Justification::centredLeft);
    itdAdjustedLabel.setJustificationType (juce::Justification::centredLeft);

    auto setupSlider = [] (juce::Slider& slider, double minimum, double maximum, double interval, const juce::String& suffix)
    {
        slider.setRange (minimum, maximum, interval);
        slider.setTextValueSuffix (suffix);
        ui::styleSliderTextBox (slider);
    };

    symmetrizeLabel.setText (juce::String::fromUTF8("공통 HRIR 대칭 기준"), juce::dontSendNotification);
    ipsilateralAngleLabel.setText (juce::String::fromUTF8("같은 쪽 귀 방향각"), juce::dontSendNotification);
    contralateralAngleLabel.setText (juce::String::fromUTF8("반대쪽 귀 방향각"), juce::dontSendNotification);
    itdOffsetLabel.setText (juce::String::fromUTF8("ITD 추가 오프셋"), juce::dontSendNotification);
    elevationAngleLabel.setText (juce::String::fromUTF8("스피커 고도"), juce::dontSendNotification);

    setupSlider (ipsilateralAngleSlider, 5.0, 90.0, 5.0, " deg");
    setupSlider (contralateralAngleSlider, 5.0, 90.0, 5.0, " deg");
    setupSlider (itdOffsetSlider, -40.0, 40.0, 1.0, " us");
    symmetrizeBox.addItem (juce::String::fromUTF8("왼쪽 HRTF 기준"), 1);
    symmetrizeBox.addItem (juce::String::fromUTF8("오른쪽 HRTF 기준"), 2);
    ui::styleComboBox (symmetrizeBox);
    elevationAngleBox.addItem ("-30 deg", 1);
    elevationAngleBox.addItem ("0 deg", 2);
    elevationAngleBox.addItem ("+30 deg", 3);
    ui::styleComboBox (elevationAngleBox);

    symmetrizeBox.setSelectedId (currentSettings.symmetrizeReference == shared_dummy_head::SymmetrizeReference::right ? 2 : 1,
                                 juce::dontSendNotification);
    const auto elevationItemId = currentSettings.elevationAngleDeg <= -15 ? 1
                              : currentSettings.elevationAngleDeg >= 15 ? 3
                              : 2;
    elevationAngleBox.setSelectedId (elevationItemId, juce::dontSendNotification);

    ipsilateralAngleSlider.setValue ((double) currentSettings.ipsilateralAngleDeg, juce::dontSendNotification);
    contralateralAngleSlider.setValue ((double) currentSettings.contralateralAngleDeg, juce::dontSendNotification);
    itdOffsetSlider.setValue ((double) currentSettings.crossEarItdOffsetUs, juce::dontSendNotification);

    symmetrizeBox.onChange = [this]
    {
        if (! suppressCallbacks)
            pushSettingsFromControls();
    };

    elevationAngleBox.onChange = [this]
    {
        if (! suppressCallbacks)
            pushSettingsFromControls();
    };

    ipsilateralAngleSlider.onValueChange = [this]
    {
        if (suppressCallbacks)
            return;

        if (contralateralFollowsIpsilateral
            || contralateralAngleSlider.getValue() < ipsilateralAngleSlider.getValue())
        {
            const juce::ScopedValueSetter<bool> suppress (suppressCallbacks, true);
            contralateralAngleSlider.setValue (ipsilateralAngleSlider.getValue(), juce::dontSendNotification);
            contralateralFollowsIpsilateral = true;
        }

        pushSettingsFromControls();
    };

    contralateralAngleSlider.onValueChange = [this]
    {
        if (suppressCallbacks)
            return;

        if (contralateralAngleSlider.getValue() < ipsilateralAngleSlider.getValue())
        {
            const juce::ScopedValueSetter<bool> suppress (suppressCallbacks, true);
            contralateralAngleSlider.setValue (ipsilateralAngleSlider.getValue(), juce::dontSendNotification);
            contralateralFollowsIpsilateral = true;
        }
        else
        {
            contralateralFollowsIpsilateral = std::abs (contralateralAngleSlider.getValue() - ipsilateralAngleSlider.getValue()) < 0.5;
        }

        pushSettingsFromControls();
    };

    itdOffsetSlider.onValueChange = [this]
    {
        if (! suppressCallbacks)
            pushSettingsFromControls();
    };

    for (auto* component : { static_cast<juce::Component*> (&descriptionLabel),
                             static_cast<juce::Component*> (&symmetrizeLabel),
                             static_cast<juce::Component*> (&symmetrizeBox),
                             static_cast<juce::Component*> (&elevationAngleLabel),
                             static_cast<juce::Component*> (&elevationAngleBox),
                             static_cast<juce::Component*> (&ipsilateralAngleLabel),
                             static_cast<juce::Component*> (&ipsilateralAngleSlider),
                             static_cast<juce::Component*> (&contralateralAngleLabel),
                             static_cast<juce::Component*> (&contralateralAngleSlider),
                             static_cast<juce::Component*> (&itdOffsetLabel),
                             static_cast<juce::Component*> (&itdOffsetSlider),
                             static_cast<juce::Component*> (&itdOriginalLabel),
                             static_cast<juce::Component*> (&itdAdjustedLabel) })
    {
        if(auto* label=dynamic_cast<juce::Label*>(component))
        {label->setFont(juce::FontOptions(16.f));label->setMinimumHorizontalScale(1.f);}
        addAndMakeVisible (*component);
    }

    symmetrizeBox.setDescription(descriptionLabel.getText());
    descriptionLabel.setVisible(false);
    refreshTimingLabels();
    ui::applyThemeRecursively (*this);
}

void SharedHrirSettingsComponent::resized()
{
    auto area = getLocalBounds().reduced (16);

    auto layoutRow = [&area] (juce::Label& label, juce::Slider& slider)
    {
        auto row = area.removeFromTop (46);
        label.setBounds (row.removeFromLeft (180));
        slider.setBounds (row);
        area.removeFromTop (8);
    };

    auto comboRow = area.removeFromTop (34);
    symmetrizeLabel.setBounds (comboRow.removeFromLeft (180));
    symmetrizeBox.setBounds (comboRow.removeFromLeft (170));
    area.removeFromTop (12);

    comboRow = area.removeFromTop (34);
    elevationAngleLabel.setBounds (comboRow.removeFromLeft (180));
    elevationAngleBox.setBounds (comboRow.removeFromLeft (140));
    area.removeFromTop (12);

    layoutRow (ipsilateralAngleLabel, ipsilateralAngleSlider);
    layoutRow (contralateralAngleLabel, contralateralAngleSlider);
    layoutRow (itdOffsetLabel, itdOffsetSlider);

    auto infoRow = area.removeFromTop (24);
    itdOriginalLabel.setBounds (infoRow);
    area.removeFromTop (4);
    infoRow = area.removeFromTop (24);
    itdAdjustedLabel.setBounds (infoRow);
}

void SharedHrirSettingsComponent::pushSettingsFromControls()
{
    auto nextSettings = currentSettings;
    nextSettings.symmetrizeReference = symmetrizeBox.getSelectedId() == 2
        ? shared_dummy_head::SymmetrizeReference::right
        : shared_dummy_head::SymmetrizeReference::left;
    nextSettings.elevationAngleDeg = elevationAngleBox.getSelectedId() == 1 ? -30
                                    : elevationAngleBox.getSelectedId() == 3 ? 30
                                    : 0;
    nextSettings.ipsilateralAngleDeg = (int) std::lround (ipsilateralAngleSlider.getValue());
    nextSettings.contralateralAngleDeg = (int) std::lround (contralateralAngleSlider.getValue());
    nextSettings.crossEarItdOffsetUs = (int) std::lround (itdOffsetSlider.getValue());
    nextSettings.sanitise();

    {
        const juce::ScopedValueSetter<bool> suppress (suppressCallbacks, true);
        symmetrizeBox.setSelectedId (nextSettings.symmetrizeReference == shared_dummy_head::SymmetrizeReference::right ? 2 : 1,
                                     juce::dontSendNotification);
        elevationAngleBox.setSelectedId (nextSettings.elevationAngleDeg <= -15 ? 1
                                        : nextSettings.elevationAngleDeg >= 15 ? 3
                                        : 2,
                                        juce::dontSendNotification);
        ipsilateralAngleSlider.setValue ((double) nextSettings.ipsilateralAngleDeg, juce::dontSendNotification);
        contralateralAngleSlider.setValue ((double) nextSettings.contralateralAngleDeg, juce::dontSendNotification);
        itdOffsetSlider.setValue ((double) nextSettings.crossEarItdOffsetUs, juce::dontSendNotification);
    }

    currentSettings = nextSettings;
    contralateralFollowsIpsilateral = currentSettings.contralateralAngleDeg == currentSettings.ipsilateralAngleDeg;
    refreshTimingLabels();

    if (changedCallback)
        changedCallback (currentSettings);
}

void SharedHrirSettingsComponent::refreshTimingLabels()
{
    juce::String loadError;
    if (timingSource == nullptr)
    {
        auto loaded = shared_dummy_head::loadBuiltInSofaSource();
        timingSource = std::move (loaded.source);
        loadError = std::move (loaded.error);
    }
    const auto timing = timingSource != nullptr
        ? shared_dummy_head::describeSharedDummyHeadTiming (timingSource, currentSettings)
        : shared_dummy_head::TimingInfo { 0.0, 0.0, loadError };
    itdOriginalLabel.setTooltip(timing.error);
    itdAdjustedLabel.setTooltip(timing.error);
    if (! timing)
    {
        itdOriginalLabel.setText (juce::String::fromUTF8("선택한 HRTF의 원본 ITD: 확인 불가"),
                                  juce::dontSendNotification);
        itdAdjustedLabel.setText (juce::String::fromUTF8("선택한 HRTF의 조정 ITD: 확인 불가"),
                                  juce::dontSendNotification);
        return;
    }

    itdOriginalLabel.setText (juce::String::fromUTF8("선택한 HRTF의 원본 ITD: ") + juce::String (timing.originalItdUs, 1) + " us",
                              juce::dontSendNotification);
    itdAdjustedLabel.setText (juce::String::fromUTF8("선택한 HRTF의 조정 ITD: ") + juce::String (timing.adjustedItdUs, 1) + " us",
                              juce::dontSendNotification);
}
} // namespace xtc
