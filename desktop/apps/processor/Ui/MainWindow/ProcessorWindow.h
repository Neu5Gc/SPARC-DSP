#pragma once

#include "JuceIncludes.h"
#include <functional>

namespace xtc
{
class AppStateStore;
class AudioEngine;
class OmnidirectionalMeasurementComponent;
class RoutingComponent;

namespace ui
{
class MeasurementCloseGuard;
void connectRoomMeasurementRouting (OmnidirectionalMeasurementComponent&, AudioEngine&, RoutingComponent&);
void requestWindowClose (MeasurementCloseGuard&,
                         std::function<void (std::function<void()>)> requestProjectClose,
                         std::function<void()> close);
}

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

