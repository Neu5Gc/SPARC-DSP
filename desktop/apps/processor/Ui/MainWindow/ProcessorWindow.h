#pragma once

#include "JuceIncludes.h"

namespace xtc
{
class AppStateStore;

class ProcessorWindow : public juce::DocumentWindow
{
public:
    explicit ProcessorWindow (AppStateStore&);
    ~ProcessorWindow() override;

    void closeButtonPressed() override;
    void requestClose();
    bool showUxLabReviewRoute(const juce::String&);
    juce::StringArray uxLabReviewRoutes() const;
    bool keyPressed (const juce::KeyPress&) override;
    void visibilityChanged() override;
    void minimisationStateChanged (bool isNowMinimised) override;

private:
    friend class ProcessorApplication;
    static juce::Result checkConstructionUnwind (const juce::File& scratchDirectory);

    void activateCurrentPageIfShowing();
    void saveWindowState();

    AppStateStore& appStateStore;
};
} // namespace xtc

