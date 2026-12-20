#pragma once

#include "JuceIncludes.h"
#include "Persistence/AppStateStore.h"

#include <memory>
#include <vector>

namespace xtc
{
namespace ui { class SparcLookAndFeel; }
class ProcessorWindow;
class MeasurementWindow;

class ProcessorApplication : public juce::JUCEApplication
{
public:
    enum class LaunchMode
    {
        processor = 0,
        capture
    };

    ProcessorApplication();
    ~ProcessorApplication() override;

    const juce::String getApplicationName() override;
    const juce::String getApplicationVersion() override;
    bool moreThanOneInstanceAllowed() override;

    void initialise (const juce::String& commandLine) override;
    void shutdown() override;
    void systemRequestedQuit() override;
    void anotherInstanceStarted (const juce::String& commandLine) override;

private:
    struct TrackerSetup;
    std::unique_ptr<TrackerSetup> trackerSetup;
    struct ReviewCapture;
    std::unique_ptr<ReviewCapture> reviewCapture;
    void captureReview();
    juce::File reviewOutputDirectory;
    bool nativeReviewMode = false;
    std::unique_ptr<ui::SparcLookAndFeel> lookAndFeel;
    juce::ApplicationProperties applicationProperties;
    std::unique_ptr<AppStateStore> appStateStore;
    std::unique_ptr<juce::InterProcessLock> instanceLock;
    std::unique_ptr<juce::DocumentWindow> mainWindow;
    LaunchMode launchMode = LaunchMode::processor;
};
} // namespace xtc

