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
    void enablementChanged() override;
private:
    void edited();
    void updateControls();
    int getStatusHeight (int availableWidth) const;
    double savedMonoLatencyBudgetMs = 100.0;
    bool hasSavedMonoLatencyBudget = false;
    mutable int cachedStatusWidth = -1, cachedStatusHeight = 62;
    generation::Settings settings;
    bool expanded = false, updating = false;
    bool retiredImprovedSelection = false;
    bool sharedInput = false, bundleInput = false, yawAxis = false;
    double inputMotionRange = 0.0;
    juce::Label kindLabel { {}, juce::String::fromUTF8("필터 생성기") };
    juce::ComboBox kindSelector;
    juce::TextButton detailsButton { juce::String::fromUTF8("상세 설정") };
    juce::Label raceLabel { {}, juce::String::fromUTF8("RACE 모델") }, penaltyLabel { {}, juce::String::fromUTF8("정규화") }, strengthLabel { {}, juce::String::fromUTF8("강도") };
    juce::Label leftGainLabel { {}, juce::String::fromUTF8("왼쪽 경로 감쇠") }, rightGainLabel { {}, juce::String::fromUTF8("오른쪽 경로 감쇠") };
    juce::Label leftDelayLabel { {}, juce::String::fromUTF8("왼쪽 경로 지연") }, rightDelayLabel { {}, juce::String::fromUTF8("오른쪽 경로 지연") };
    juce::Label rangeLabel { {}, juce::String::fromUTF8("설계 위치") }, statusLabel;
    juce::ComboBox raceSelector, penaltySelector, strengthSelector, rangeSelector;
    juce::Label monoLabel { {}, juce::String::fromUTF8("공통 성분 보정") }, monoQualityLabel { {}, juce::String::fromUTF8("보정 품질") }, monoLatencyLabel { {}, juce::String::fromUTF8("기존 지연 한도") };
    juce::ComboBox monoSelector, monoQualitySelector, monoLatencySelector;
    juce::Slider leftGain, rightGain, leftDelay, rightDelay;
    juce::ToggleButton shapingButton { juce::String::fromUTF8("약한 시간 응답 조정") }, positionButton { juce::String::fromUTF8("위치 변화 페널티") };
};
} // namespace xtc
