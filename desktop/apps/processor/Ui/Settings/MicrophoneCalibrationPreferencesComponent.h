#pragma once

#include "JuceIncludes.h"
#include "Measurements/MicrophoneCalibrationProfile.h"
#include "Measurements/RoomCorrectionWorkspace.h"

#include <cstdint>
#include <memory>

namespace xtc
{
class AppStateStore;

/** Shared room-correction microphone frequency-response calibration manager. */
class MicrophoneCalibrationPreferencesComponent final : public juce::Component,
                                                        private juce::ChangeListener
{
public:
    MicrophoneCalibrationPreferencesComponent (AppStateStore&,
                                                std::shared_ptr<measurements::RoomCorrectionWorkspace>);
    ~MicrophoneCalibrationPreferencesComponent() override;

    int getPreferredHeight (int width) const noexcept;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    friend struct MicrophoneCalibrationPreferencesTestAccess;
    friend struct MicrophoneCalibrationLoadTestAccess;
    class LoadJob;
    void beginLoad();
    void loadFile (const juce::File&);
    void installLoad (int generation, measurements::MicrophoneCalibrationLoadResult);
    void clear();
    void publish (measurements::MicrophoneCalibrationState, const juce::String& = {});
    void refreshControls();
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    AppStateStore& appStateStore;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace;
    juce::ThreadPool loadPool { 1 };
    int loadGeneration = 0;
    std::uint64_t loadWorkspaceGeneration = 0;
    bool loading = false;
    juce::String loadWarnings;
    juce::Label title { {}, juce::String::fromUTF8 ("측정 마이크 FR 보정") };
    juce::Label status;
    juce::TextButton loadButton { juce::String::fromUTF8 ("FR 파일 불러오기") };
    juce::TextButton clearButton { juce::String::fromUTF8 ("FR 보정 지우기") };
    juce::ToggleButton useFrToggle { juce::String::fromUTF8 ("마이크 FR 보정 사용") };
    juce::ComboBox conventionBox;
    std::unique_ptr<juce::FileChooser> chooser;
};
} // namespace xtc
