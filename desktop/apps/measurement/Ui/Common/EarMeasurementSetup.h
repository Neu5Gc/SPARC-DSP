#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include <array>
#include <cmath>

namespace xtc::measurement_ui
{
// Presentation only: does not select a device, emit audio or certify placement.
class EarMeasurementSetup final : public juce::Component
{
public:
    EarMeasurementSetup()
    {
        setComponentID ("measurement.ears.setup");
        addAndMakeVisible (guide);
        guide.setFont (juce::FontOptions (ui::secondaryFontSize));
        guide.setColour (juce::Label::textColourId, ui::textColour());
        guide.setJustificationType (juce::Justification::topLeft);
        guide.setMinimumHorizontalScale (1.0f);
    }
    static juce::String inputSummary (std::array<int, 2> inputs, bool two)
    {
        const auto name = [] (int input) { return input < 0 ? juce::String (juce::String::fromUTF8 ("선택 안 됨"))
            : juce::String::fromUTF8 ("입력 ") + juce::String (input + 1); };
        return two ? juce::String::fromUTF8 ("왼쪽 귀: ") + name (inputs[0])
            + juce::String::fromUTF8 ("; 오른쪽 귀: ") + name (inputs[1])
            : juce::String::fromUTF8 ("단일 마이크: ") + name (inputs[0]);
    }
    void setSetup (std::array<int, 2> inputs, bool headphone, int mode)
    {
        auto value = inputSummary (inputs, mode == 1) + "\n";
        value += headphone
            ? mode == 1 ? juce::String::fromUTF8 ("배치: 왼쪽·오른쪽 귀 안 또는 각 커플러에 마이크를 두고 헤드폰을 착용하세요.")
                : mode == 2 ? juce::String::fromUTF8 ("배치: 같은 마이크/커플러를 왼쪽에 두세요. 왼쪽 완료 뒤 오른쪽으로 옮기고 측정 방식을 바꾸세요.")
                            : juce::String::fromUTF8 ("배치: 왼쪽을 측정한 같은 마이크/커플러를 오른쪽으로 옮기세요. 마이크 입력과 게인은 유지하세요.")
            : juce::String::fromUTF8 ("배치: 왼쪽·오른쪽 귀 마이크를 같은 깊이로 고정하고 머리를 유지하세요. 실제 입력 신호는 레벨 확인에서 확인하세요.");
        value += headphone ? juce::String::fromUTF8 ("\n결과: HpIR 2채널 L→왼쪽 귀 / R→오른쪽 귀. BRIR 교차 경로는 포함하지 않습니다. 연결 확인은 소리·레벨·착용 검사가 아닙니다.")
                           : juce::String::fromUTF8 ("\n결과: BRIR 4경로 FLL, FLR, FRL, FRR. 헤드폰 보정용 HpIR과 다른 원본입니다.");
        if (guide.getText() != value) guide.setText (value, juce::dontSendNotification);
    }
    int preferredHeight (int width) const
    {
        const auto border = guide.getBorderSize();
        return border.getTopAndBottom() + (int) std::ceil (ui::calculateTextHeight (guide.getText(),
            (float) juce::jmax (100, width - border.getLeftAndRight()), guide.getFont(), ui::textColour()));
    }
    juce::String summary() const { return guide.getText(); }
    void resized() override { guide.setBounds (getLocalBounds()); }
private:
    juce::Label guide;
};
}
