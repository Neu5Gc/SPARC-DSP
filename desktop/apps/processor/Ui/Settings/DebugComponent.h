#pragma once

#include "JuceIncludes.h"

#include "Audio/Engine/AudioEngine.h"

namespace xtc
{
class DebugComponent : public juce::Component,
                       private juce::ChangeListener,
                       private juce::Timer
{
public:
    explicit DebugComponent (AudioEngine&);
    ~DebugComponent() override;

    int getPreferredContentHeight (int width) const;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    friend struct DebugVisibilityTestAccess;
    class VisibilityWatcher final : public juce::ComponentMovementWatcher
    {
    public:
        explicit VisibilityWatcher(DebugComponent& component)
            :juce::ComponentMovementWatcher(&component),owner(component){}
        void componentMovedOrResized(bool,bool) override {}
        void componentPeerChanged() override { owner.updateActivity(); }
        void componentVisibilityChanged() override { owner.updateActivity(); }
    private:
        DebugComponent& owner;
    };
    void updateActivity();
    void changeListenerCallback (juce::ChangeBroadcaster* source) override;
    void timerCallback() override;
    void refreshConsole();

    AudioEngine& audioEngine;
    juce::Label infoLabel;
    juce::TextButton refreshButton { "Refresh Diagnostics" };
    juce::TextEditor consoleEditor;
    bool presentationReady=false;
    VisibilityWatcher visibilityWatcher{*this};
};
}
