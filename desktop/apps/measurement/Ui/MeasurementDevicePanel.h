#pragma once

#include "JuceIncludes.h"

#include <functional>

namespace xtc
{
class MeasurementDevicePanel : public juce::Component
{
public:
    ~MeasurementDevicePanel() override = default;
    virtual int getPreferredHeight (int width) const = 0;
    virtual void setMeasurementCaptureActive (bool active) = 0;
    virtual void setPreferredHeightChangedCallback (std::function<void()> callback) = 0;
    virtual void appendMeasurementLogLine (const juce::String& line) = 0;
    // Explicit message-thread support request; implementations must not scan devices.
    virtual juce::String getDebugReport() const { return {}; }
};
}
