#pragma once

#include "JuceIncludes.h"

namespace xtc
{
class AppStateStore;

class MeasurementWindow : public juce::DocumentWindow
{
public:
    explicit MeasurementWindow (AppStateStore&);
    ~MeasurementWindow() override;

    void closeButtonPressed() override;
    bool keyPressed (const juce::KeyPress&) override;
    void paintOverChildren (juce::Graphics&) override;

private:
    void saveWindowState();

    AppStateStore& appStateStore;
};
} // namespace xtc

