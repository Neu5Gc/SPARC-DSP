#pragma once

#include "../../Audio/MeasurementAudioEngine.h"
#include "UiTheme.h"

namespace xtc::measurement_ui
{
// Explicit control-thread selection only. Opening the menu is the sole device
// enumeration point; refresh reads the engine's selected-device snapshot.
class MeasurementMicrophoneSelector final : public juce::Component
{
public:
    static constexpr int preferredHeight = 100;

    explicit MeasurementMicrophoneSelector (MeasurementAudioEngine& engineToUse) : engine (engineToUse)
    {
        addAndMakeVisible (chooseButton);
        addAndMakeVisible (statusLabel);
        chooseButton.setComponentID ("measurement-microphone-device");
        chooseButton.setTooltip (juce::String::fromUTF8 ("측정용 Windows 마이크를 선택합니다. ASIO 출력과 프로그램 입력은 유지됩니다."));
        statusLabel.setComponentID ("measurement-microphone-status");
        statusLabel.setJustificationType (juce::Justification::topLeft);
        statusLabel.setMinimumHorizontalScale (1.0f);
        statusLabel.setColour (juce::Label::textColourId, ui::textColour());
        ui::styleSecondaryButton (chooseButton);
        chooseButton.onClick = [this] { showDevices(); };
        refresh();
    }

    std::function<void()> onChanged, onHeightChanged;
    int contentHeight() const noexcept { return statusLabel.isVisible() ? preferredHeight : ui::controlHeight; }
    std::function<bool()> isBlocked;

    void refresh()
    {
        const auto name = engine.measurementMicrophoneName();
        chooseButton.setButtonText (juce::String::fromUTF8 ("측정 마이크: ")
            + (name.isEmpty() ? juce::String::fromUTF8 ("기본 오디오 장치 입력") : name) + "...");
        const bool independent = engine.measurementMicrophoneId().isNotEmpty();
        const bool showStatus = independent || lastError.isNotEmpty();
        const bool reflow = showStatus != statusLabel.isVisible();
        auto status = lastError.isNotEmpty() ? lastError : independent ? engine.measurementMicrophoneStatus() : juce::String();
        if (independent)
            status += juce::String::fromUTF8 ("\n독립 마이크 클록: 음향 전파 지연 인증은 별도 검증이 필요합니다.");
        statusLabel.setText (status, juce::dontSendNotification);
        statusLabel.setTooltip (status);
        statusLabel.setVisible (showStatus);
        if (reflow && onHeightChanged) onHeightChanged();
    }

    void resized() override
    {
        auto area = getLocalBounds();
        chooseButton.setBounds (area.removeFromTop (ui::controlHeight));
        area.removeFromTop (4);
        statusLabel.setBounds (area);
    }

private:
    bool blocked() const { return ! isEnabled() || engine.isMeasurementWorkflowBusy() || (isBlocked && isBlocked()); }

    void showDevices()
    {
        if (blocked()) return;
        juce::PopupMenu menu;
        menu.addItem (1, juce::String::fromUTF8 ("기본 오디오 장치 입력"), true, engine.measurementMicrophoneId().isEmpty());
        juce::StringArray ids;
        for (const auto& device : engine.availableMeasurementMicrophones())
        {
            ids.add (device.id);
            menu.addItem (ids.size() + 1, device.name, true, device.id == engine.measurementMicrophoneId());
        }
        juce::Component::SafePointer<MeasurementMicrophoneSelector> safeThis (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&chooseButton),
            [safeThis, ids] (int result)
            {
                if (safeThis == nullptr || result <= 0 || safeThis->blocked()) return;
                if (result != 1 && ! juce::isPositiveAndBelow (result - 2, ids.size())) return;
                const auto id = result == 1 ? juce::String() : ids[result - 2];
                safeThis->lastError = safeThis->engine.setMeasurementMicrophone (id);
                safeThis->refresh();
                if (safeThis->lastError.isEmpty() && safeThis->onChanged) safeThis->onChanged();
            });
    }

    MeasurementAudioEngine& engine;
    juce::TextButton chooseButton;
    juce::Label statusLabel;
    juce::String lastError;
};
}
