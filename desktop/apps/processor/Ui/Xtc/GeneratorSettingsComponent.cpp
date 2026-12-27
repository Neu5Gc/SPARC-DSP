#include "GeneratorSettingsComponent.h"
#include "UiTheme.h"
#include <algorithm>
#include <cmath>

namespace xtc
{
namespace
{
constexpr int raceId = 1 + static_cast<int> (generation::GeneratorKind::race);
constexpr int inverseId = 1 + static_cast<int> (generation::GeneratorKind::regularized);
constexpr int basicId = 1 + static_cast<int> (generation::RaceModel::basic);
constexpr int manualId = 1 + static_cast<int> (generation::RaceModel::manual);
constexpr double strengths[] { 0.001, 0.01, 0.1 };
}

GeneratorSettingsComponent::GeneratorSettingsComponent()
{
    for (auto* label : { &kindLabel, &raceLabel, &strengthLabel, &leftGainLabel,
                         &rightGainLabel, &leftDelayLabel, &rightDelayLabel, &statusLabel })
    {
        addAndMakeVisible (*label);
        label->setColour (juce::Label::textColourId, ui::textColour());
        label->setFont (juce::FontOptions (16.0f));
    }
    statusLabel.setJustificationType (juce::Justification::topLeft);
    statusLabel.setMinimumHorizontalScale (1.0f);
    statusLabel.setComponentID ("xtc.generator.status");
    for (auto* combo : { &kindSelector, &raceSelector, &strengthSelector })
    {
        addAndMakeVisible (*combo);
        ui::styleComboBox (*combo);
    }
    addAndMakeVisible (detailsButton);
    ui::styleSecondaryButton (detailsButton);
    detailsButton.setComponentID ("xtc.generator.details");
    kindSelector.setComponentID ("xtc.generator.kind");
    raceSelector.setComponentID ("xtc.generator.raceModel");
    strengthSelector.setComponentID ("xtc.generator.strength");
    kindSelector.setName (kindLabel.getText());
    raceSelector.setName (raceLabel.getText());
    strengthSelector.setName (strengthLabel.getText());
    kindSelector.setTextWhenNothingSelected (juce::String::fromUTF8 ("새 방식 선택"));
    kindSelector.addItem (juce::String::fromUTF8 ("정규화 역필터"), inverseId);
    kindSelector.addItem ("RACE", raceId);
    kindSelector.addItem ("BeatBACCH-SPARC Master", masterId);
    raceSelector.addItem (juce::String::fromUTF8 ("기본 감쇠·지연"), basicId);
    raceSelector.addItem (juce::String::fromUTF8 ("수동 감쇠·지연"), manualId);
    strengthSelector.addItem (juce::String::fromUTF8 ("약함 (0.001)"), 1);
    strengthSelector.addItem (juce::String::fromUTF8 ("보통 (0.01)"), 2);
    strengthSelector.addItem (juce::String::fromUTF8 ("강함 (0.1)"), 3);

    kindSelector.onChange = [this]
    {
        const auto id = kindSelector.getSelectedId();
        if (updating || (id != raceId && id != inverseId && id != masterId)) return;
        const bool changed=masterSelected!=(id==masterId);
        masterSelected=id==masterId;

        // Only an explicit selection may replace an unavailable preset. Never
        // reinterpret the original parameters or label an old FIR as a new one.
        const auto kind = id == raceId ? generation::GeneratorKind::race : generation::GeneratorKind::regularized;
        auto next = settings;
        next.kind = kind;
        // A compatible preset can still carry unsupported inactive parameters.
        if (! generation::publicStereoSupported (settings) || ! generation::publicStereoSupported (next))
        {
            next = generation::Settings {};
            next.kind = kind;
        }
        if(changed && next==settings)
        {
            updateControls();
            if(onChange)onChange();
        }
        else commitEdit (next);
    };
    raceSelector.onChange = [this]
    {
        const auto id = raceSelector.getSelectedId();
        if (updating || ! raceSelector.isVisible() || (id != basicId && id != manualId)) return;
        auto next = settings;
        next.raceModel = id == basicId ? generation::RaceModel::basic : generation::RaceModel::manual;
        commitEdit (next);
    };
    strengthSelector.onChange = [this]
    {
        const auto id = strengthSelector.getSelectedId();
        if (updating || ! strengthSelector.isVisible() || id < 1 || id > 3) return;
        auto next = settings;
        next.relativeRegularization = strengths[id - 1];
        commitEdit (next);
    };
    const auto slider = [this] (juce::Slider& value, const juce::Label& label, bool delay, size_t side)
    {
        addAndMakeVisible (value);
        value.setName (label.getText());
        value.setSliderStyle (juce::Slider::LinearHorizontal);
        value.setTextBoxStyle (juce::Slider::TextBoxRight, false, 90, 26);
        value.setRange (delay ? 0.0 : -60.0, delay ? 900.0 : -0.45, delay ? 1.0 : 0.05);
        value.setTextValueSuffix (delay ? " us" : " dB");
        value.setScrollWheelEnabled (false);
        ui::styleSliderTextBox (value);
        value.onValueChange = [this, &value, delay, side]
        {
            if (updating || ! value.isVisible()) return;
            auto next = settings;
            (delay ? next.raceDelayUs : next.raceAttenuationDb)[side] = value.getValue();
            commitEdit (next);
        };
    };
    slider (leftGain, leftGainLabel, false, 0);
    slider (rightGain, rightGainLabel, false, 1);
    slider (leftDelay, leftDelayLabel, true, 0);
    slider (rightDelay, rightDelayLabel, true, 1);
    detailsButton.onClick = [this]
    {
        expanded = ! expanded;
        updateControls();
        resized();
        if (onPreferredHeightChanged) onPreferredHeightChanged();
    };
    setSettings (settings);
}

void GeneratorSettingsComponent::setSettings (const generation::Settings& next)
{
    const int oldHeight = getPreferredHeight();
    {
        const juce::ScopedValueSetter<bool> guard (updating, true);
        settings = next;
        const bool available = generation::publicStereoSupported (settings);
        if(!available || settings.kind!=generation::GeneratorKind::regularized)masterSelected=false;
        kindSelector.setSelectedId (masterSelected ? masterId : available ? static_cast<int> (settings.kind) + 1 : 0, juce::dontSendNotification);
        if (available)
        {
            raceSelector.setSelectedId (static_cast<int> (settings.raceModel) + 1, juce::dontSendNotification);
            int strengthId = 0;
            for (int i = 0; i != 3; ++i)
                if (settings.relativeRegularization == strengths[i]) strengthId = i + 1;
            if (strengthId != 0)
                strengthSelector.setSelectedId (strengthId, juce::dontSendNotification);
            else
                strengthSelector.setText (juce::String::fromUTF8 ("저장값 ") +
                    juce::String::formatted ("%.6g", settings.relativeRegularization), juce::dontSendNotification);
            leftGain.setValue (settings.raceAttenuationDb[0], juce::dontSendNotification);
            rightGain.setValue (settings.raceAttenuationDb[1], juce::dontSendNotification);
            leftDelay.setValue (settings.raceDelayUs[0], juce::dontSendNotification);
            rightDelay.setValue (settings.raceDelayUs[1], juce::dontSendNotification);
        }
        updateControls();
        resized();
    }
    if (oldHeight != getPreferredHeight() && onPreferredHeightChanged) onPreferredHeightChanged();
}

void GeneratorSettingsComponent::commitEdit (const generation::Settings& next)
{
    if (next == settings || ! generation::publicStereoSupported (next)) return;
    setSettings (next);
    if (onChange) onChange();
}

void GeneratorSettingsComponent::setInputContext (bool shared, bool measuredBundle, double, bool)
{
    if (shared == sharedInput && measuredBundle == bundleInput) return;
    const int oldHeight = getPreferredHeight();
    sharedInput = shared;
    bundleInput = measuredBundle;
    updateControls();
    resized();
    if (oldHeight != getPreferredHeight() && onPreferredHeightChanged) onPreferredHeightChanged();
}

int GeneratorSettingsComponent::getStatusHeight (int availableWidth) const
{
    const int width = std::max (1, availableWidth > 0 ? availableWidth : (getWidth() > 0 ? getWidth() : 720));
    if (cachedStatusWidth != width)
    {
        const auto border = statusLabel.getBorderSize();
        const auto textHeight = ui::calculateTextHeight (statusLabel.getText(),
            static_cast<float> (std::max (1, width - border.getLeftAndRight() - 4)),
            statusLabel.getFont(), ui::textColour());
        cachedStatusHeight = std::max (30, static_cast<int> (std::ceil (textHeight)) + border.getTopAndBottom() + 4);
        cachedStatusWidth = width;
    }
    return cachedStatusHeight;
}

int GeneratorSettingsComponent::getPreferredHeight (int availableWidth) const
{
    if (! generation::publicStereoSupported (settings)) return 36 + getStatusHeight (availableWidth);
    if (! expanded) return 36;
    const bool manual = settings.kind == generation::GeneratorKind::race &&
                        settings.raceModel == generation::RaceModel::manual;
    return 36 + 34 + (manual ? 136 : 0) + getStatusHeight (availableWidth);
}

void GeneratorSettingsComponent::updateControls()
{
    const bool available = generation::publicStereoSupported (settings);
    const bool race = settings.kind == generation::GeneratorKind::race;
    const bool manual = race && settings.raceModel == generation::RaceModel::manual;
    const bool editing = expanded && available;
    detailsButton.setVisible (available);
    detailsButton.setButtonText (expanded ? juce::String::fromUTF8 ("설정 접기") : juce::String::fromUTF8 ("상세 설정"));
    raceLabel.setVisible (editing && race);
    raceSelector.setVisible (editing && race);
    strengthLabel.setVisible (editing && !race && !masterSelected);
    strengthSelector.setVisible (editing && !race && !masterSelected);
    for (auto* label : { &leftGainLabel, &rightGainLabel, &leftDelayLabel, &rightDelayLabel })
        label->setVisible (editing && manual);
    for (auto* control : { &leftGain, &rightGain, &leftDelay, &rightDelay })
        control->setVisible (editing && manual);

    juce::String status;
    if (! available)
        status = juce::String::fromUTF8 ("저장된 설정을 이 버전에서 사용할 수 없습니다. 새 방식을 선택하면 그 방식의 기본값으로 시작합니다.");
    else
    {
        status = sharedInput ? juce::String::fromUTF8 ("공유 모델")
               : bundleInput ? juce::String::fromUTF8 ("측정 BRIR 세트")
                             : juce::String::fromUTF8 ("측정 BRIR");
        status += manual ? juce::String::fromUTF8 (" · 좌우 경로의 감쇠량과 지연을 직접 조정합니다.")
                : race ? juce::String::fromUTF8 (" · 기본 RACE로 경로별 감쇠와 지연을 설정합니다.")
                       : juce::String::fromUTF8 (" · 정규화 강도를 높이면 역필터의 과도한 증폭을 줄일 수 있습니다.");
    }
    if(masterSelected)status=juce::String::fromUTF8("48 kHz 개인 BRIR · 스테레오는 Master V2, 통합 공간 재생은 정면 FIR를 사용합니다.");
    if (statusLabel.getText() != status)
    {
        cachedStatusWidth = -1;
        statusLabel.setText (status, juce::dontSendNotification);
        statusLabel.setTooltip (status);
    }
    statusLabel.setVisible (! available || expanded);
}

void GeneratorSettingsComponent::resized()
{
    auto area = getLocalBounds();
    auto row = [&] (juce::Label& label, juce::Component& control)
    {
        if (! control.isVisible()) return;
        auto r = area.removeFromTop (28);
        area.removeFromTop (6);
        label.setBounds (r.removeFromLeft (juce::jmin (148, getWidth() / 3)));
        control.setBounds (r);
    };
    auto first = area.removeFromTop (30);
    area.removeFromTop (6);
    if (detailsButton.isVisible())
    {
        detailsButton.setBounds (first.removeFromRight (96));
        first.removeFromRight (8);
    }
    kindLabel.setBounds (first.removeFromLeft (juce::jmin (148, first.getWidth() / 3)));
    kindSelector.setBounds (first);
    row (raceLabel, raceSelector);
    row (leftGainLabel, leftGain);
    row (rightGainLabel, rightGain);
    row (leftDelayLabel, leftDelay);
    row (rightDelayLabel, rightDelay);
    row (strengthLabel, strengthSelector);
    statusLabel.setBounds (area);
}
} // namespace xtc
