#pragma once

#include "Spatialization/SpatialSweepImport.h"

#include <atomic>
#include <functional>
#include <memory>

namespace xtc
{
class SpatialSweepImportComponent final : public juce::Component, private juce::Timer
{
public:
    SpatialSweepImportComponent (
        std::function<void (const std::vector<spatial::BrirAssignment>&, const juce::String&)> onImported);
    ~SpatialSweepImportComponent() override;
    struct SharedState; // Job payload only; no component/UI ownership.
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    friend struct SpatialSweepImportUiTestAccess;
    void choose (juce::TextEditor&);
    void analyse();
    void importAccepted();
    void timerCallback() override;
    spatial::SweepImportOptions snapshot() const;
    std::function<void (const std::vector<spatial::BrirAssignment>&, const juce::String&)> onImported;
    std::shared_ptr<SharedState> state;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Label title, status, mappingLabel, ringingHelp;
    juce::ComboBox layoutTemplate;
    juce::ToggleButton wideUsesFrontOmni { juce::String::fromUTF8("머리 회전으로 와이드 녹음: FL / FR 무지향 재사용") };
    juce::ToggleButton attenuateIsolatedRinging { juce::String::fromUTF8("고립된 긴 잔향 감쇠") };
    juce::TextEditor mainBinaural, wideBinaural, mainOmni, wideOmni, reference, outputFolder, channelOrder;
    juce::Slider omniChannel, duration, lowHz, highHz, referenceStart;
    juce::TextEditor resultDetails;
    juce::TextButton chooseMain { juce::String::fromUTF8("기본 양 귀 녹음...") }, chooseWide { juce::String::fromUTF8("와이드 양 귀 녹음...") };
    juce::TextButton chooseMainOmni { juce::String::fromUTF8("기본 무지향 녹음...") }, chooseWideOmni { juce::String::fromUTF8("와이드 무지향 녹음...") };
    juce::TextButton chooseReference { juce::String::fromUTF8("기준 신호...") }, chooseOutput { juce::String::fromUTF8("새 출력 폴더...") };
    juce::TextButton analyseButton { juce::String::fromUTF8("분석") }, importButton { juce::String::fromUTF8("검토한 결과 가져오기") };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpatialSweepImportComponent)
};
}