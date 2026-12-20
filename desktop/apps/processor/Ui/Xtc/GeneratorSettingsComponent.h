#pragma once
#include "JuceIncludes.h"
#include "Xtc/Generation/GeneratorSettings.h"
#include <functional>

namespace xtc
{
// A bounded editor only. Input construction and generation belong to the owner.
class GeneratorSettingsComponent final : public juce::Component
{
public:
    GeneratorSettingsComponent();
    void setSettings (const generation::Settings&);
    generation::Settings getSettings() const { return settings; }
    void setInputContext (bool shared, bool measuredBundle, double motionRange, bool yaw);
    int getPreferredHeight (int availableWidth = 0) const;
    std::function<void()> onChange;
    std::function<void()> onPreferredHeightChanged;
    void resized() override;

private:
    void commitEdit (const generation::Settings&);
    void updateControls();
    int getStatusHeight (int availableWidth) const;
    mutable int cachedStatusWidth = -1, cachedStatusHeight = 0;
    generation::Settings settings;
    bool expanded = false, updating = false;
    bool sharedInput = false, bundleInput = false;

    juce::Label kindLabel { {}, juce::String::fromUTF8 ("필터 생성기") };
    juce::ComboBox kindSelector;
    juce::TextButton detailsButton { juce::String::fromUTF8 ("상세 설정") };
    juce::Label raceLabel { {}, juce::String::fromUTF8 ("RACE 모델") };
    juce::Label strengthLabel { {}, juce::String::fromUTF8 ("정규화 강도") };
    juce::Label leftGainLabel { {}, juce::String::fromUTF8 ("왼쪽 경로 감쇠") };
    juce::Label rightGainLabel { {}, juce::String::fromUTF8 ("오른쪽 경로 감쇠") };
    juce::Label leftDelayLabel { {}, juce::String::fromUTF8 ("왼쪽 경로 지연") };
    juce::Label rightDelayLabel { {}, juce::String::fromUTF8 ("오른쪽 경로 지연") };
    juce::Label statusLabel;
    juce::ComboBox raceSelector, strengthSelector;
    juce::Slider leftGain, rightGain, leftDelay, rightDelay;
};
} // namespace xtc
