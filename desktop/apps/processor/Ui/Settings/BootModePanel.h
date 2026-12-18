#pragma once
#include "JuceIncludes.h"

namespace xtc
{
class BootModePanel final : public juce::Component
{
public:
    BootModePanel();
    static int preferredHeight(int width) { return width<760 ? 170 : 130; }
    void resized() override { info.setBounds(getLocalBounds().reduced(16)); }
private:
    juce::Label info;
};
}
