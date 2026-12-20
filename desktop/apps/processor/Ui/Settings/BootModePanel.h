#pragma once
#include "JuceIncludes.h"
#include <mutex>

namespace xtc
{
// Only the explicitly elevated helper touches BCD. Merely opening Preferences
// reads the running kernel and does not start a helper, request UAC or change BCD.
int bootPolicyHelperMain(const juce::String&);
juce::var readRunningBootPolicy();
class BootModePanel final : public juce::Component, private juce::Timer
{
public:
    using Runner = std::function<juce::var(const juce::String&)>;
    explicit BootModePanel(Runner = {});
    ~BootModePanel() override;
    void paint(juce::Graphics&) override;
    void resized() override;
    static constexpr int height = 390;
    static int preferredHeight(int width){return width<760?505:height;}
private:
    void begin(const juce::String& operation);
    void timerCallback() override;
    struct State {std::mutex lock;bool complete=false;juce::var result;};
    std::shared_ptr<State> pending;
    Runner runner;
    void checkUpdates();
    juce::TextButton driver { juce::String::fromUTF8 ("시험 드라이버 파일·안내") };
    juce::TextButton updates { juce::String::fromUTF8 ("업데이트 확인") };
    juce::TextButton release { juce::String::fromUTF8 ("변경 내용·다운로드") };
    juce::Label version;
    juce::String releaseTag;
    std::shared_ptr<State> updateRequest;
    juce::Label title,running,saved,notice,feedback;
    juce::ComboBox selection;
    juce::TextButton refresh{juce::String::fromUTF8("저장된 모드 읽기 (관리자)...")},apply{juce::String::fromUTF8("다음 시작 모드 저장...")};
};
}
