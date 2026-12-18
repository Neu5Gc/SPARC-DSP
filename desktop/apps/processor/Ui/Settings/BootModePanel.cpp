#include "BootModePanel.h"
namespace xtc
{
BootModePanel::BootModePanel()
{
    info.setText(juce::String::fromUTF8("SPARC DSP  ·  AGPLv3\n이 버전은 부팅 설정이나 드라이버 서명 정책을 변경하지 않습니다. 가상 AVR은 호환 장치가 설치되어 있을 때 사용하세요."),juce::dontSendNotification);
    info.setJustificationType(juce::Justification::centredLeft);
    info.setColour(juce::Label::textColourId,juce::Colours::lightgrey);
    addAndMakeVisible(info);
}
}
