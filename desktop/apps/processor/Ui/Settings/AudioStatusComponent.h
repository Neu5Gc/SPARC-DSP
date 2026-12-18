#pragma once

#include "Audio/Engine/AudioEngine.h"
#include "Ui/Spatial/PlaybackReadiness.h"
#include <functional>

namespace xtc
{
class AudioStatusComponent final : public juce::Component, private juce::Timer
{
public:
    explicit AudioStatusComponent(AudioEngine&);
    ~AudioStatusComponent() override;
    void activatePage();
    std::function<void()> onOpenInputSettings;
    std::function<juce::String()> readOutputHoldReason;
    void setAdvancedExpanded(bool);
    bool isAdvancedExpanded() const noexcept { return advancedExpanded; }
    int getPreferredContentHeight(int width) const;
    void paint(juce::Graphics&) override;
    void resized() override;
    // Formats a bounded immutable snapshot; exposed for fixture rendering.
    void updateReadout(const RealtimeAudioDiagnostics&);
    juce::String diagnosticText() const;
    bool isStatusTimerRunning() const noexcept { return isTimerRunning(); }
    unsigned getPresentationRevision() const noexcept { return presentationRevision; }

private:
    friend struct AudioStatusTestAccess;
    class VisibilityWatcher final : public juce::ComponentMovementWatcher
    {
    public:
        explicit VisibilityWatcher(AudioStatusComponent& component)
            :juce::ComponentMovementWatcher(&component),owner(component){}
        void componentMovedOrResized(bool,bool) override {}
        void componentPeerChanged() override { owner.updateActivity(); }
        void componentVisibilityChanged() override { owner.updateActivity(); }
    private:
        AudioStatusComponent& owner;
    };
    void updateActivity();
    void timerCallback() override;
    void refresh();
    void put(juce::Label&,const juce::String&);
    void updateReadoutSnapshot(const RealtimeAudioDiagnostics&,ProcessorInputSourceMode,
        const avr::Diagnostics&,const LoopbackCaptureDiagnostics&,int activeInputChannels);
    int layoutContent(int width,bool apply);
    AudioEngine& engine;
    PlaybackCallbackProgress callbackProgress;
    juce::Viewport viewport;
    juce::Component content;
    juce::TextButton copyButton{juce::String::fromUTF8("진단 복사")};
    juce::TextButton advancedButton;
    juce::TextButton inputSettingsButton{juce::String::fromUTF8("입력 설정 열기...")};
    bool advancedExpanded=false;
    juce::Label inputStatus,outputStatus,inputDetails,help,callback,signal,transport,loopback,warmup,gain,flow,gates,readiness,trim,health,history,footnote;
    std::array<juce::Label,5> headers;
    std::array<std::array<juce::Label,5>,7> rows;
    unsigned presentationRevision=0;
    VisibilityWatcher visibilityWatcher{*this};
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioStatusComponent)
};
}
