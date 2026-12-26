#pragma once

#include "../Audio/MeasurementAudioEngine.h"
#include "../Audio/AtmosFilePlayer.h"
#include "Measurements/LayoutSweepSequence.h"
#include "Common/MeasurementWorkflowHeader.h"
#include "Common/EarMeasurementSetup.h"
#include "Common/MeasurementInputMemory.h"
#include "JuceIncludes.h"
#include "BrirPoseGuide.h"

#include <atomic>
#include <functional>
#include <memory>
#include <limits>

namespace xtc
{
struct PlaybackOutputState;
/** Layout-aware raw BRIR/ORIR capture. Codec authoring is an external step. */
class LayoutSweepMeasurementComponent final : public juce::Component,
                                              private juce::Timer,
                                              private juce::AsyncUpdater
{
public:
    LayoutSweepMeasurementComponent (MeasurementAudioEngine&,
                                     std::function<spatial::SpatialLayout()> currentLayout,
                                     bool headphoneMeasurement = false);
    // True acknowledges a newly opened measured-file draft, never Apply.
    std::function<bool(const juce::File&)> onHeadphoneCorrection;
    ~LayoutSweepMeasurementComponent() override;
    void activatePage();
    std::function<std::optional<measurement_ui::BrirPose>()> poseProvider;
    // Select the measurement family without changing the frozen prior result.
    bool setMicrophoneFamily (bool binaural);
    void setPlaybackSource (std::function<const PlaybackOutputState*()>);
    bool usesBinauralMicrophones() const { return mode.getSelectedId() == 1; }
    bool canExportImpulseResponses() const;
    // Told once on the message thread how an export ended. A closed folder
    // dialog gives an empty message and no folder.
    using ExportReport = std::function<void (bool succeeded, juce::String message, juce::File folder)>;
    bool exportImpulseResponses (ExportReport report = {});
    void resized() override;
    void visibilityChanged() override;

private:
    friend struct LayoutSweepMeasurementTestAccess;
    class Page;
    class Job;
    struct JobResult;
    enum class Action { exportPackage, loadPackage, prepareDirect, prepareExternal, recover, exportResponse, useHeadphone };
    using Sequence = measurements::LayoutSweepSequence;
    using Recovery = measurements::LayoutSweepRecovery;

    void setLayout (spatial::SpatialLayout, const std::vector<measurements::LayoutSweepMapping>* = nullptr);
    void chooseDirectory (Action);
    void importRecording();
    void chooseAtmosFile (bool executable);
    void prepareAtmos();
    void playAtmos();
    void pollAtmos();
    void startCapture (bool external, bool withPlayer = false);
    bool duplicateHeadphoneOutputs() const;
    void clearPendingEar();
    void guideTick();
    bool takePoseSample(bool recording);
    void stopGuide(const juce::String&);
    int captureNoteHeight (int width) const;
    void speakGuide(const juce::String&);
    void updateGuideControls();
    void captureFinished (MeasurementCaptureResult, int generation);
    void launch (Action, const juce::File& = {}, MeasurementCaptureResult = {});
    void install (std::shared_ptr<JobResult>, int generation);
    void cancel();
    void finish (const juce::String&);
    void reportExport (bool succeeded, const juce::String& message, const juce::File& folder = {});
    ExportReport exportReport;
    void invalidateSequence();
    void updateControls();
    juce::String connectionReadiness (bool external) const;
    juce::String connectionSignature() const;
    void checkConnections();
    void refreshMicrophoneChoices();
    void chooseInputs (std::array<int, 2> inputs);
    void rebuildMicrophoneChoices();
    void updateWorkflowSummary();
    void layoutContent();
    void layoutHeadphoneContent();
    bool acceptHeadphoneResult (const std::shared_ptr<const Sequence>&, const std::shared_ptr<const Recovery>&);
    void timerCallback() override;
    void handleAsyncUpdate() override;

    MeasurementAudioEngine& engine;
    AtmosFilePlayer atmosPlayer;
    juce::File atmosExecutable, atmosMedia;
    std::vector<AtmosFilePlayer::Device> atmosDevices;
    bool atmosCapture = false;
    juce::String atmosFailure, displayedPlayerMessage;
    std::function<spatial::SpatialLayout()> currentLayoutProvider;
    std::function<const PlaybackOutputState*()> playbackSource;
    void refreshPlaybackLayout();
    bool playbackLayoutMatches() const;
    bool canInstallRecording (bool live) const;
    bool followPlayback = false, playbackValid = false, playbackEntryPending = false;
    juce::String playbackTopology;
    juce::ThreadPool worker { 1 };
    juce::ToggleButton guideEnabled, guideVoice;
    juce::Slider goalYaw, goalX, goalZ;
    juce::Label goalYawLabel, goalXLabel, goalZLabel, guideStatus;
    measurement_ui::BrirPoseGoal goal;
    std::optional<measurement_ui::BrirPose> originPose, stablePose, latestPose;
    juce::var pendingPose, resultPose;
    std::shared_ptr<JobResult> waitingForFrame;
    std::uint64_t preparedSequence = 0;
    bool guiding = false, guidedSweep = false, poseFailed = false, announced = false;
    double armedAt = 0, stableSince = 0, lastPoseAt = 0, nextSpeech = 0, silentAfter = 0;
    juce::String guideReason, guideConnection;
    std::shared_ptr<std::atomic<int>> speechState;
    std::shared_ptr<std::atomic<bool>> cancelToken;
    std::shared_ptr<const Sequence> sequence, capturedSequence;
    std::shared_ptr<const Recovery> recovery;
    std::array<int, 2> captureInputs { 0, 1 }, resultInputs { 0, 1 };
    int resultInputCount = 2, generation = 0;
    std::uint64_t captureDeviceGeneration = 0;
    juce::String captureOutputTopology;
    bool busy = false, capturing = false, workflowHeld = false, postProcessingHeld = false;
    Action activeAction = Action::prepareDirect;
    bool externalCapture = false;
    const bool headphones;
    bool fixedMicrophoneFamily = false;
    bool subwooferCountExplicit = false;
    std::uint64_t microphoneChoiceGeneration = std::numeric_limits<std::uint64_t>::max();
    juce::BigInteger displayedMicrophoneInputs;
    juce::String displayedMicrophoneDevice;
    measurement_ui::MeasurementInputMemory inputMemory;
    std::array<int, 2> shownInputs { 0, 1 };
    int headphoneCaptureMode = 1;
    struct HeadphoneEar
    {
        std::shared_ptr<const Sequence> sequence;
        std::shared_ptr<const Recovery> recovery;
        int input = 0, response = 0, receiver = 0;
        std::uint64_t deviceGeneration = 0;
        juce::String outputTopology;
    };
    std::array<HeadphoneEar,2> headphonePair;
    HeadphoneEar pendingHeadphoneLeft;
    juce::String resultTransport, pendingTransport;
    spatial::SpatialLayout layout;
    std::vector<spatial::LayoutKind> presetKinds;

    juce::Viewport viewport;
    std::unique_ptr<Page> page;
    measurement_ui::MeasurementWorkflowHeader workflowHeader;
    measurement_ui::EarMeasurementSetup earSetup;
    juce::TextButton checkConnectionsButton;
    juce::Label connectionStatus;
    juce::String checkedConnectionSignature;
    juce::Label title, note, mappingTitle, captureTitle, resultTitle;
    juce::Label layoutLabel, mappingHeader, modeLabel, leftLabel, rightLabel;
    juce::Label durationLabel, levelLabel, packageStatus, status, resultStatus;
    juce::Label mappingNote, captureNote;
    juce::Label atmosStatus, atmosTrackLabel, atmosNote;
    juce::ComboBox preset, mode, atmosDevice, subwoofers;
    juce::Label subwooferLabel{{},"Subwoofers (measured last)"};
    juce::ComboBox leftInput, rightInput;
    juce::Slider duration, level, atmosTrack;
    juce::TextButton choosePlayer { "Choose mpv.exe..." }, chooseMedia { "Choose Atmos file..." };
    juce::TextButton refreshHdmi { "Refresh HDMI outputs" }, preparePlayer { "Check bitstream" };
    juce::TextButton playOnly { "Play file" }, playAndRecord { "Play and record" }, stopPlayer { "Stop playback" };
    juce::ToggleButton receiverTools { "External receiver / encoded-file measurement" };
    juce::TextButton useCurrent { "Use Spatializer layout" };
    juce::TextButton exportPackage { "Export PCM package..." };
    juce::TextButton loadPackage { "Load sweep package..." };
    juce::TextButton recordExternal { "Record external playback" };
    juce::TextButton importWav { "Import recorded WAV..." };
    juce::TextButton measureDirect { "Measure interface outputs" };
    juce::TextButton swapInputs { "Swap left / right" };
    juce::TextButton stop { "Cancel" };
    juce::TextButton exportResponse { "Export raw responses..." };
    juce::TextButton useHeadphone { "Save + open correction draft..." };
    std::vector<std::unique_ptr<juce::Label>> directionLabels;
    std::vector<std::unique_ptr<juce::Label>> angleLabels;
    std::vector<std::unique_ptr<juce::Slider>> outputChannels, outputTrims;
    std::vector<std::unique_ptr<juce::Slider>> azimuths, elevations;
    std::unique_ptr<juce::FileChooser> chooser;
};
}
