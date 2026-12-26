#include "Common/MeasurementChannelLevels.h"
#include "Common/MeasurementCaptureQuality.h"
#include "OmnidirectionalMeasurementComponent.h"

#include "Measurements/RoomCorrectionApplyRequest.h"
#include "Measurements/MeasurementSetExporter.h"
#include "Measurements/OmnidirectionalMeasurementPolicy.h"
#include "Brir/BrirPreviewPlotUtils.h"
#include "Common/ImpulseWindowSettingsComponent.h"
#include "Common/MeasurementPageLayout.h"
#include "Common/MeasurementResultPlotModel.h"
#include "Common/MeasurementResultsControls.h"
#include "UiTheme.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
constexpr int cardGap = 16;
constexpr int cardCorner = 18;
constexpr int rowHeight = 30;
// At this width both sweep range values and the channel-level action fit
// in a half-width column without compressing their numeric editors.
constexpr int splitCaptureWidth = 1180;
constexpr int connectionRowCount = 5;
constexpr int connectionRowsHeight = connectionRowCount * (rowHeight + 8)
    + measurement_ui::MeasurementMicrophoneSelector::preferredHeight + 8;
int captureCardHeight (int width) noexcept
{
    return width >= splitCaptureWidth ? 660 + measurement_ui::MeasurementMicrophoneSelector::preferredHeight + 8
        - connectionRowCount * (rowHeight + 8) + rowHeight + 8
        : 660 + measurement_ui::MeasurementMicrophoneSelector::preferredHeight + 8;
}
constexpr int verificationControlsHeight = 88;
constexpr int previewCardHeight = 540;
// 36 px insets + 150 label + 150 start + 40 separator + 150 end = 526.
// Keep another 34 px for the fixed range row; Results uses its existing
// taller export layout below 560 px inner width. Other measurement policies
// retain the shared 600 px default.
constexpr int minimumOmniCardWidth = 560;

// Measurement-owned selection tiles never open a filter editor.
class MeasurementOutputSelectionButton final : public juce::TextButton
{
public:
    void paintButton (juce::Graphics& g, bool, bool) override
    {
        const auto bounds = getLocalBounds().toFloat().reduced (2.0f);
        g.setColour (ui::bodyColour());
        g.fillRoundedRectangle (bounds, 6.0f);
        g.setColour (getToggleState() ? ui::accentColour() : ui::textColour().withAlpha (0.25f));
        g.drawRoundedRectangle (bounds, 6.0f, getToggleState() ? 3.0f : 1.0f);
        g.setColour (ui::textColour().withAlpha (isEnabled() ? 1.0f : 0.45f));
        g.setFont (juce::FontOptions (18.0f));
        xtc::ui::drawFittedText (g, getButtonText(), getLocalBounds().reduced (8), juce::Justification::centred, 2);
    }
};

int resultsCardHeightForWidth (int cardWidth) noexcept
{
    const auto contentWidth = juce::jmax (0, cardWidth - 36);
    const auto exportControlsHeight =
        measurement_ui::MeasurementResultsControls::preferredHeightFor (contentWidth);
    // Insets, title, common export controls, editor selector/actions, and mic correction.
    return 36 + 28 + 8 + exportControlsHeight + 16 + rowHeight + 8 + 34 + 16
         + 26 + 6 + 32 + 10 + 52 + 10 + 28 + 8 + 30 + 8;
}

std::vector<int> activeChannelIndices (const juce::BigInteger& channels)
{
    std::vector<int> result;
    for (auto channel = channels.findNextSetBit (0); channel >= 0; channel = channels.findNextSetBit (channel + 1))
        result.push_back (channel);
    return result;
}

float dbToGain (double db)
{
    return juce::Decibels::decibelsToGain ((float) db, -100.0f);
}

juce::String channelName (const juce::String& prefix, int physicalChannel)
{
    return juce::String (prefix) + " " + juce::String (physicalChannel + 1);
}

bool usableTimingForOutput (const measurements::AcousticTimingMetadata& timing, OutputRole role)
{
    return measurements::isUsableAcousticTiming (timing)
        && (timing.status != measurements::AcousticTimingStatus::referenceAligned || role == OutputRole::lfe);
}

bool usableTimingForOutput (const measurements::AcousticTimingResult& timing, OutputRole role)
{
    if (timing.status == measurements::AcousticTimingStatus::valid)
        return true;
    measurements::AcousticTimingMetadata metadata;
    metadata.status = timing.status;
    metadata.referenceOutputIndex = 0; // Actual reference index is checked by the capture/catalog contract.
    metadata.referenceOriginSample = timing.referenceOriginSample;
    metadata.confidence = timing.confidence;
    metadata.snrDb = timing.snrDb;
    metadata.clockDriftAvailable = timing.clockDriftAvailable;
    metadata.clockDriftPpm = timing.clockDriftPpm;
    return usableTimingForOutput (metadata, role);
}

int commonStoredTimingReference (const measurements::MeasurementResultSet& resultSet)
{
    const auto selected = resultSet.selectedPathsInExportOrder();
    auto reference = -1;
    for (const auto& path : selected)
    {
        if (path.acousticTiming.status == measurements::AcousticTimingStatus::legacyUnknown
            || path.acousticTiming.referenceOutputIndex < 0)
            return -1;

        if (reference < 0)
            reference = path.acousticTiming.referenceOutputIndex;
        else if (reference != path.acousticTiming.referenceOutputIndex)
            return -1;
    }

    return reference;
}

}

class OmnidirectionalMeasurementComponent::BatchCaptureAnalysisJob final : public juce::ThreadPoolJob
{
public:
    BatchCaptureAnalysisJob (
        juce::Component::SafePointer<OmnidirectionalMeasurementComponent> ownerToNotify,
        int generationToNotify,
        MeasurementCaptureResult captureToAnalyse,
        std::vector<BatchCaptureTarget> targetsToAnalyse,
        BrirMeasurementProcessor::PreparedSweep markerSweepToUse,
        BrirMeasurementProcessor::PreparedSweep targetSweepToUse,
        BrirMeasurementProcessor::ProcessingOptions processingOptionsToUse,
        measurements::MicrophoneCalibrationState calibrationToUse,
        measurements::AcousticTimingSettings timingSettingsToUse)
        : juce::ThreadPoolJob ("omnidirectional-batch-capture-analysis"),
          owner (std::move (ownerToNotify)),
          generation (generationToNotify),
          capture (std::move (captureToAnalyse)),
          targets (std::move (targetsToAnalyse)),
          markerSweep (std::move (markerSweepToUse)),
          targetSweep (std::move (targetSweepToUse)),
          processingOptions (processingOptionsToUse),
          calibration (std::move (calibrationToUse)), timingSettings (timingSettingsToUse)
    {
    }

    JobStatus runJob() override
    {
        std::vector<CaptureAnalysisResult> analysedTargets;
        analysedTargets.reserve (targets.size());
        for (const auto& target : targets)
        {
            if (shouldExit())
                return jobHasFinished;

            CaptureAnalysisResult analysed;
            analysed.playbackOutputChannel = target.playbackOutputChannel;
            analysed.routingOutputIndex = target.routingOutputIndex;
            analysed.measurementInputChannel = capture.inputChannels[0];
            analysed.responseCalibrationIdentity = capture.responseCalibrationIdentity;
            analysed.outputRole = target.outputRole;
            analysed.capturedOutputChannelCount =
                target.capturedOutputChannelCount;
            analysed.capturedOutputRoles = target.capturedOutputRoles;
            auto transaction = measurements::extractAcousticTimingTransaction (
                capture.recordedInputs[0], target.timingSchedule);
            if (! transaction)
            {
                analysed.timing.status = measurements::AcousticTimingStatus::invalid;
                analysed.timing.failureReason =
                    "The target transaction is outside the batch capture timeline";
                analysedTargets.push_back (std::move (analysed));
                juce::MessageManager::callAsync ([owner = owner,
                                                  generation = generation,
                                                  completed = (int) analysedTargets.size(),
                                                  total = (int) targets.size()]
                {
                    if (owner != nullptr)
                        owner->handleBatchAnalysisProgress (completed, total, generation);
                });
                continue;
            }

            auto targetTimingSettings = timingSettings;
            targetTimingSettings.allowReferenceAlignedTarget = target.allowReferenceAlignedTarget
                && target.outputRole == OutputRole::lfe;
            std::vector<float> targetRecording;
            if (capture.independentMicrophoneClock)
            {
                auto recovery = measurements::recoverIndependentAcousticTiming (
                    transaction->recording, markerSweep, targetSweep,
                    transaction->schedule, targetTimingSettings);
                analysed.timing = recovery.timing;
                if (recovery)
                    targetRecording = measurements::extractAcousticTimingTargetRecording (
                        recovery.recording, recovery.schedule);
                else
                    analysed.pass.error = recovery.error; // Never export an uncorrected independent-clock pass.
            }
            else
            {
                analysed.timing = measurements::analyseAcousticTiming (
                    transaction->recording, markerSweep, targetSweep,
                    transaction->schedule, targetTimingSettings);
                targetRecording = measurements::extractAcousticTimingTargetRecording (
                    transaction->recording, transaction->schedule);
            }
            if (shouldExit())
                return jobHasFinished;

            analysed.targetSliceAvailable = ! targetRecording.empty();

            if (analysed.targetSliceAvailable)
            {
                auto options = processingOptions;
                options.excitationGainLinear=capture.excitationGainAt(target.timingSchedule.targetStartSample);
                options.directPeakHintSample =
                    analysed.timing.status == measurements::AcousticTimingStatus::valid
                        ? analysed.timing.targetDirectPeakSample : -1;
                if (analysed.timing.status == measurements::AcousticTimingStatus::referenceAligned)
                {
                    options.cropStartHintSample = analysed.timing.targetCropStartSample;
                    options.fdwEnabled = false;
                    // Keep the original tail when low-frequency pre-ringing moves the crop earlier.
                    // Mono deconvolution retains targetRecording.size() samples.
                    const auto routeSamples = (long long) std::ceil (
                        juce::jmax (0.0, targetTimingSettings.maximumRouteSeconds) * capture.sampleRate);
                    const auto earlierCropSamples = juce::jmax ((long long) 0,
                        (long long) BrirMeasurementProcessor::expectedDeconvolvedPeakOffset (targetSweep)
                            - options.cropStartHintSample);
                    const auto availableSamples = juce::jmax ((long long) 0,
                        (long long) targetRecording.size() - options.cropStartHintSample);
                    options.outputLength = (int) juce::jmin ((long long) std::numeric_limits<int>::max(),
                        juce::jmin (availableSamples,
                            (long long) options.outputLength + routeSamples + earlierCropSamples));
                }

                analysed.pass = BrirMeasurementProcessor::processCapturedMonoPass (
                    targetRecording, capture.sampleRate, targetSweep, options);
                if (analysed.pass.available
                    && measurements::omnidirectionalPolicyForRole (analysed.outputRole).allowCorrection)
                {
                    const auto defaults = measurements::CorrectionSettings {};
                    analysed.targetLevelCalibration = calibration;
                    analysed.initialTargetLevel = measurements::estimateDefaultCorrectionTargetLevel (
                        analysed.pass.finalResponses[0], analysed.pass.sampleRate,
                        defaults.correctionLowHz,
                        std::min (defaults.correctionHighHz, analysed.pass.sampleRate * 0.45),
                        &calibration);
                }
            }

            analysedTargets.push_back (std::move (analysed));
            juce::MessageManager::callAsync ([owner = owner,
                                              generation = generation,
                                              completed = (int) analysedTargets.size(),
                                              total = (int) targets.size()]
            {
                if (owner != nullptr)
                    owner->handleBatchAnalysisProgress (completed, total, generation);
            });
        }

        if (shouldExit())
            return jobHasFinished;

        juce::MessageManager::callAsync ([owner = owner,
                                          generation = generation,
                                          analysed = std::move (analysedTargets)]() mutable
        {
            if (owner != nullptr)
                owner->handleBatchAnalysisFinished (std::move (analysed), generation);
        });
        return jobHasFinished;
    }

private:
    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> owner;
    int generation = 0;
    MeasurementCaptureResult capture;
    std::vector<BatchCaptureTarget> targets;
    BrirMeasurementProcessor::PreparedSweep markerSweep;
    BrirMeasurementProcessor::PreparedSweep targetSweep;
    BrirMeasurementProcessor::ProcessingOptions processingOptions;
    measurements::MicrophoneCalibrationState calibration;
    measurements::AcousticTimingSettings timingSettings;
};

class OmnidirectionalMeasurementComponent::CalibrationLoadJob final : public juce::ThreadPoolJob
{
public:
    CalibrationLoadJob (juce::Component::SafePointer<OmnidirectionalMeasurementComponent> ownerToNotify,
                        int generationToNotify,
                        juce::File fileToLoad)
        : juce::ThreadPoolJob ("omnidirectional-microphone-calibration-load"),
          owner (std::move (ownerToNotify)),
          generation (generationToNotify),
          file (std::move (fileToLoad))
    {
    }

    JobStatus runJob() override
    {
        auto result = measurements::loadMicrophoneCalibrationFile (file);
        if (shouldExit())
            return jobHasFinished;

        juce::MessageManager::callAsync ([owner = owner, generation = generation, result = std::move (result)]() mutable
        {
            if (owner != nullptr)
                owner->installMicrophoneCalibrationLoad (generation, std::move (result));
        });
        return jobHasFinished;
    }

private:
    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> owner;
    int generation = 0;
    juce::File file;
};

class OmnidirectionalMeasurementComponent::TargetSnapshotLoadJob final : public juce::ThreadPoolJob
{
public:
    TargetSnapshotLoadJob (juce::Component::SafePointer<OmnidirectionalMeasurementComponent> ownerToNotify,
                           int generationToNotify,
                           juce::File fileToLoad)
        : juce::ThreadPoolJob ("omnidirectional-room-correction-target-load"),
          owner (std::move (ownerToNotify)),
          generation (generationToNotify),
          file (std::move (fileToLoad))
    {
    }

    JobStatus runJob() override
    {
        measurements::RoomCorrectionTargetSnapshot snapshot;
        juce::String error;
        const auto loaded = measurements::readRoomCorrectionTargetSnapshot (file, snapshot, error);
        if (shouldExit())
            return jobHasFinished;

        juce::MessageManager::callAsync ([owner = owner,
                                          generation = generation,
                                          loaded,
                                          snapshot = std::move (snapshot)]() mutable
        {
            if (owner != nullptr)
                owner->installStandaloneTargetSnapshotLoad (generation, loaded, std::move (snapshot));
        });
        return jobHasFinished;
    }

private:
    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> owner;
    int generation = 0;
    juce::File file;
};

OmnidirectionalMeasurementComponent::OmnidirectionalMeasurementComponent (AppStateStore& store,
                                                                           MeasurementAudioEngine& engine,
                                                                           std::function<void(bool)> captureLockChangedToUse,
                                                                           std::shared_ptr<measurements::RoomCorrectionWorkspace> workspaceToUse)
    : appStateStore (store),
      audioEngine (engine),
      microphoneSelector (engine),
      captureLockChanged (std::move (captureLockChangedToUse)),
      roomCorrectionWorkspace (workspaceToUse != nullptr
                                   ? std::move (workspaceToUse)
                                   : std::make_shared<measurements::RoomCorrectionWorkspace>())
{
    addAndMakeVisible (microphoneSelector);
    microphoneSelector.isBlocked = [this]
    {
        return ! captureConfigurationEnabled || sharedSessionBusy || isActionActive()
            || captureAnalysisInFlight || calibrationLoadActive || targetSnapshotLoadActive;
    };
    microphoneSelector.onChanged = [this]
    {
        invalidateInlineFeatureEditor();
        channelChoicesInitialised = false;
        refreshChannelChoices();
        updateMeasurementInputIdentity (currentMicrophoneIdentity(), false);
        updateMicrophoneCalibrationControls();
        updateSummary();
    };
    roomCorrectionWorkspace->addChangeListener (this);
    addChildComponent (inlineFeatureHost);
    inlineFeatureHost.onStackChanged = [this]
    {
        updatePlayedLevel(); // The level editor may have changed the output trims.
        resized();
        const auto changed = onPreferredHeightChanged;
        if (changed) changed();
    };
    previewPlot = std::make_unique<measurement_ui::MeasurementResultPlotComponent>();
    liveMonitor = std::make_unique<measurement_ui::MeasurementLiveMonitorComponent>();
    liveMonitor->setChannels ({ { juce::String::fromUTF8("측정 입력"), juce::Colour (0xff367c66) } });
    liveMonitor->setNumericReadoutsVisible (true);
    addAndMakeVisible (*previewPlot);
    addAndMakeVisible (*liveMonitor);
    addAndMakeVisible (workflowHeader);
    addAndMakeVisible (resultHandoff);
    resultHandoff.read = [this] { return readResultHandoff(); };
    resultHandoff.onReviewDesign = [this] (const measurement_ui::MeasurementHandoffIdentity& identity)
    {
        const auto state = readResultHandoff();
        if (state.identity != identity || ! state.canReviewDesign() || ! correctionDesignRequested) return;
        const auto callback = correctionDesignRequested;
        callback (identity);
    };
    resultHandoff.onPreferredHeightChanged = [this]
    {
        resized();
        if (onPreferredHeightChanged) onPreferredHeightChanged();
    };
    resultHandoff.setState (readResultHandoff());

    for (auto* label : { &captureTitle, &captureActionsTitle, &captureActionStatus, &resultsTitle, &previewTitle, &outputLabel, &targetOutputLabel, &measurementInputLabel,
                         &timingReferenceOutputLabel, &timingReferenceDistanceLabel,
                         &sweepRangeLabel, &sweepRangeToLabel, &durationLabel, &gainLabel, &levelBandLabel, &capturedChannelLabel,
                         &arrivalMethodLabel, &previewModeLabel, &smoothingLabel, &playedLevelLabel,
                         &microphoneCalibrationTitle, &microphoneCalibrationStatusLabel })
        addAndMakeVisible (*label);

    measurementOutputsTitle.setText (juce::String::fromUTF8("측정할 출력"), juce::dontSendNotification);
    measurementOutputsTitle.setFont (juce::FontOptions (18.0f, juce::Font::bold));
    measurementOutputsTitle.setComponentID ("measurement.setup.outputs");
    measurementOutputsHint.setFont (juce::FontOptions (14.0f));
    measurementOutputsHint.setJustificationType (juce::Justification::topLeft);
    measurementOutputsHint.setMinimumHorizontalScale (1.0f);
    measurementOutputsHint.setComponentID ("measurement.setup.outputs.hint");
    // Korean display captions; stable control IDs and saved values are unchanged.
    channelLevelsButton.setButtonText (juce::String::fromUTF8 ("채널 레벨..."));
    refreshChannelsButton.setButtonText (juce::String::fromUTF8 ("새로 고침"));
    clearCaptureButton.setButtonText (juce::String::fromUTF8 ("선택 응답 지우기"));
    impulseWindowButton.setButtonText (juce::String::fromUTF8 ("IR 구간"));
    loadMicrophoneCalibrationButton.setButtonText (juce::String::fromUTF8 ("보정 파일 불러오기..."));
    clearMicrophoneCalibrationButton.setButtonText (juce::String::fromUTF8 ("보정 지우기"));
    applyMicrophoneFrequencyResponseToggle.setButtonText (juce::String::fromUTF8 ("주파수 응답 보정 사용"));

    addAndMakeVisible (measurementOutputsTitle);
    addAndMakeVisible (measurementOutputsHint);
    measurementOutputsTitle.setVisible (audioEngine.isProcessorIntegrated());
    measurementOutputsHint.setVisible (audioEngine.isProcessorIntegrated());
    measureButton.setComponentID("measurement.capture.start");checkLevelsButton.setComponentID("measurement.capture.levelCheck");
    measurement_ui::styleWorkflowSection(captureTitle,1);measurement_ui::styleWorkflowSection(captureActionsTitle,2);measurement_ui::styleWorkflowSection(resultsTitle,3);
    captureTitle.setComponentID("measurement.setup.title");captureActionsTitle.setComponentID("measurement.capture.title");resultsTitle.setComponentID("measurement.review.title");
    captureActionStatus.setComponentID("measurement.capture.state");captureActionStatus.setJustificationType(juce::Justification::topLeft);captureActionStatus.setMinimumHorizontalScale(1.f);
    previewTitle.setText (juce::String::fromUTF8("도달 시간·미리 보기"), juce::dontSendNotification);
    outputLabel.setText (audioEngine.isProcessorIntegrated() ? juce::String::fromUTF8("레벨 확인 출력") : juce::String::fromUTF8("재생 출력"),
                         juce::dontSendNotification);
    targetOutputLabel.setText (audioEngine.isProcessorIntegrated() ? juce::String::fromUTF8("선택한 출력") : juce::String::fromUTF8("SPARC 출력에 적용"), juce::dontSendNotification);
    measurementInputLabel.setText (juce::String::fromUTF8("마이크 입력"), juce::dontSendNotification);
    measurementInputBox.setComponentID ("measurement-input-omni");
    measurementInputBox.setTextWhenNothingSelected (juce::String::fromUTF8 ("물리 입력 선택"));
    measurementInputBox.setTextWhenNoChoicesAvailable (juce::String::fromUTF8 ("사용할 입력 없음"));
    measurementInputBox.setTooltip (juce::String::fromUTF8 ("무지향 마이크를 연결한 실제 장치 입력을 선택하세요."));
    timingReferenceOutputLabel.setText (juce::String::fromUTF8("타이밍 기준 출력"), juce::dontSendNotification);
    timingReferenceDistanceLabel.setText (juce::String::fromUTF8("기준 거리 (m)"), juce::dontSendNotification);
    sweepRangeLabel.setText (juce::String::fromUTF8("스윕 범위"), juce::dontSendNotification);
    sweepRangeToLabel.setText ("~", juce::dontSendNotification);
    sweepRangeToLabel.setJustificationType (juce::Justification::centred);
    durationLabel.setText (juce::String::fromUTF8("스윕 길이"), juce::dontSendNotification);
    gainLabel.setText (juce::String::fromUTF8("재생 게인"), juce::dontSendNotification);
    levelBandLabel.setText (juce::String::fromUTF8("레벨 확인 대역"), juce::dontSendNotification);
    capturedChannelLabel.setText (juce::String::fromUTF8("검토할 출력"), juce::dontSendNotification);
    arrivalMethodLabel.setText (juce::String::fromUTF8("시간 정렬 기준"), juce::dontSendNotification);
    previewModeLabel.setText (juce::String::fromUTF8("미리 보기"), juce::dontSendNotification);
    smoothingLabel.setText (juce::String::fromUTF8("평활화"), juce::dontSendNotification);
    microphoneCalibrationTitle.setText (juce::String::fromUTF8("측정 마이크 주파수 응답 보정"), juce::dontSendNotification);
    microphoneCalibrationStatusLabel.setJustificationType (juce::Justification::topLeft);
    microphoneCalibrationStatusLabel.setMinimumHorizontalScale (0.8f);
    playedLevelLabel.setComponentID ("measurement.playedLevel");
    playedLevelLabel.setFont (juce::FontOptions (16.0f));
    playedLevelLabel.setJustificationType (juce::Justification::topLeft);
    playedLevelLabel.setMinimumHorizontalScale (1.0f);
    playedLevelLabel.setColour (juce::Label::textColourId, ui::textColour());
    // Eight outputs do not fit the card, so the summary scrolls.
    addAndMakeVisible (summaryLabel);
    summaryLabel.setComponentID ("measurement.summary");
    summaryLabel.setMultiLine (true);
    summaryLabel.setReadOnly (true);
    summaryLabel.setCaretVisible (false);
    summaryLabel.setScrollbarsShown (true);
    summaryLabel.setWantsKeyboardFocus (false);
    ui::styleTextEditor (summaryLabel);
    for (auto* title : { &captureTitle, &resultsTitle, &previewTitle, &microphoneCalibrationTitle })
        title->setFont (juce::FontOptions (22.0f, juce::Font::bold));

    for (auto* combo : { &outputBox, &targetOutputBox, &measurementInputBox, &timingReferenceOutputBox, &levelBandBox,
                         &capturedChannelBox, &arrivalMethodBox, &previewModeBox, &smoothingBox,
                         &microphoneCurveConventionBox })
        addAndMakeVisible (*combo);

    targetOutputLabel.setVisible (true);
    targetOutputBox.setVisible (! audioEngine.isProcessorIntegrated());
    for (auto* button : { &refreshChannelsButton, &checkLevelsButton, &measureButton,
                          &clearCaptureButton,
                          &impulseWindowButton, &loadMicrophoneCalibrationButton,
                          &clearMicrophoneCalibrationButton })
        addAndMakeVisible (*button);
    addAndMakeVisible (measurementTargetsButton);
    measurementTargetsButton.setVisible (audioEngine.isProcessorIntegrated());
    measurementTargetsButton.setComponentID ("rcMeasurementTargets");
    measurementTargetsButton.onClick = [this] { showMeasurementTargetMenu(); };
    for (auto* control : { (juce::Component*) &verificationInputLabel, (juce::Component*) &verificationInputBox, (juce::Component*) &verificationLevelNote })
        addChildComponent (*control);
    verificationInputLabel.setText (juce::String::fromUTF8("검증 입력"), juce::dontSendNotification);
    verificationInputBox.setComponentID ("rcVerificationInput");
    verificationInputBox.addItem (juce::String::fromUTF8 ("유닛 L + 연결된 LFE"), 1);
    verificationInputBox.addItem (juce::String::fromUTF8 ("유닛 R + 연결된 LFE"), 2);
    verificationInputBox.setSelectedId (1, juce::dontSendNotification);
    verificationInputBox.setTooltip (juce::String::fromUTF8 ("여러 보정 출력을 검증할 때 이 XTC 이후 입력에 연결된 각 출력을 유니티 게인으로 구동합니다. 양쪽 검증은 L과 R을 각각 유니티로 구동하며 단일 출력 검증도 유니티를 유지합니다."));
    verificationLevelNote.setComponentID ("rcVerificationLevelNote");
    verificationLevelNote.setText (juce::String::fromUTF8 ("원본 측정과 같은 재생 게인과 마이크 게인에서 비교하세요. 저장된 IR 레벨은 측정 당시 조건을 기준으로 합니다."), juce::dontSendNotification);
    verificationLevelNote.setJustificationType (juce::Justification::centredLeft);
    verificationLevelNote.setMinimumHorizontalScale (1.0f);
    verificationLevelNote.setFont (juce::FontOptions (16.0f));
    for (auto* label : { &verificationInputLabel, &verificationLevelNote })
        label->setColour (juce::Label::textColourId, ui::textColour());
    for (auto* control : { (juce::Component*) &verificationInputLabel, (juce::Component*) &verificationInputBox, (juce::Component*) &verificationLevelNote })
        control->setVisible (audioEngine.isProcessorIntegrated());
    addAndMakeVisible (resultsControls);
    addAndMakeVisible (applyMicrophoneFrequencyResponseToggle);
    addAndMakeVisible (timingReferenceDistanceEditor);
    timingReferenceDistanceEditor.setInputRestrictions (12, "0123456789.");
    timingReferenceDistanceEditor.setTextToShowWhenEmpty (juce::String::fromUTF8 ("미상"), ui::textColour());
    for (auto* slider : { &durationSlider, &gainSlider, &sweepStartSlider, &sweepEndSlider,
                          })
        addAndMakeVisible (*slider);

    arrivalMethodBox.addItem (juce::String::fromUTF8 ("검증된 음향 마커"), 1);
    arrivalMethodBox.setSelectedId (1);
    arrivalMethodBox.setEnabled (false);
    previewModeBox.addItem (juce::String::fromUTF8("임펄스"), 1);
    previewModeBox.addItem (juce::String::fromUTF8("크기 응답"), 2);
    previewModeBox.setSelectedId (1);
    smoothingBox.addItem (juce::String::fromUTF8("끔"), 1);
    smoothingBox.addItem (juce::String::fromUTF8 ("1/48 옥타브"), 2);
    smoothingBox.addItem (juce::String::fromUTF8 ("1/24 옥타브"), 3);
    smoothingBox.addItem (juce::String::fromUTF8 ("1/12 옥타브"), 4);
    smoothingBox.addItem (juce::String::fromUTF8 ("1/6 옥타브"), 5);
    smoothingBox.addItem (juce::String::fromUTF8 ("1/3 옥타브"), 6);
    smoothingBox.setSelectedId (4);
    levelBandBox.addItem (juce::String::fromUTF8("스피커 (500–8000 Hz)"), 1);
    levelBandBox.addItem (juce::String::fromUTF8("저역 (20–200 Hz)"), 2);
    levelBandBox.addItem (juce::String::fromUTF8("전체 대역 (20–8000 Hz)"), 3);
    levelBandBox.setSelectedId (1);
    microphoneCurveConventionBox.addItem (juce::String::fromUTF8 ("곡선 의미 확인..."), 3);
    microphoneCurveConventionBox.addItem (juce::String::fromUTF8 ("마이크 응답 - 빼기"), 1);
    microphoneCurveConventionBox.addItem (juce::String::fromUTF8 ("보정값 - 더하기"), 2);
    microphoneCurveConventionBox.setSelectedId (3);
    durationSlider.setRange (1.0, 10.0, 0.1);
    durationSlider.setValue (5.0);
    durationSlider.setTextValueSuffix (" s");
    addAndMakeVisible(channelLevelsButton);channelLevelsButton.onClick=[this]{openChannelLevels();};
    gainSlider.setRange (-36.0, 0.0, 0.5);
    gainSlider.setValue (-18.0);
    gainSlider.setTextValueSuffix (" dB");
    sweepStartSlider.setRange (measurements::minimumMeasurementStartHz (
                                   measurements::MeasurementDomain::omnidirectional),
                               19999.0, 1.0);
    sweepStartSlider.setSkewFactorFromMidPoint (100.0);
    sweepStartSlider.setTextValueSuffix (" Hz");
    sweepEndSlider.setRange (6.0, 20000.0, 1.0);
    sweepEndSlider.setSkewFactorFromMidPoint (2000.0);
    sweepEndSlider.setTextValueSuffix (" Hz");
    const auto measurementPreferences = appStateStore.loadMeasurementPreferences();
    sweepStartSlider.setValue (
        juce::jlimit (sweepStartSlider.getMinimum(), sweepStartSlider.getMaximum(),
                      measurementPreferences.omnidirectionalSweepStartHz),
        juce::dontSendNotification);
    sweepEndSlider.setValue (
        juce::jlimit (sweepEndSlider.getMinimum(), sweepEndSlider.getMaximum(),
                      measurementPreferences.omnidirectionalSweepEndHz),
        juce::dontSendNotification);
    if (sweepStartSlider.getValue() >= sweepEndSlider.getValue())
    {
        sweepStartSlider.setValue (10.0, juce::dontSendNotification);
        sweepEndSlider.setValue (20000.0, juce::dontSendNotification);
    }
    sweepStartSlider.onValueChange = [this]
    {
        if (sweepStartSlider.getValue() >= sweepEndSlider.getValue())
            sweepEndSlider.setValue (juce::jmin (sweepEndSlider.getMaximum(),
                                                sweepStartSlider.getValue() + 1.0),
                                     juce::dontSendNotification);
        updatePlayedLevel();
    };
    sweepEndSlider.onValueChange = [this]
    {
        if (sweepEndSlider.getValue() <= sweepStartSlider.getValue())
            sweepStartSlider.setValue (juce::jmax (sweepStartSlider.getMinimum(),
                                                  sweepEndSlider.getValue() - 1.0),
                                       juce::dontSendNotification);
        updatePlayedLevel();
    };
    durationSlider.onValueChange = gainSlider.onValueChange = [this] { updatePlayedLevel(); };
    refreshChannelsButton.onClick = [this] { refreshChannelChoices(); };
    outputBox.onChange = [this]
    {
        const auto matchingTarget = outputBox.getSelectedId();
        if (targetOutputBox.indexOfItemId (matchingTarget) >= 0)
            targetOutputBox.setSelectedId (matchingTarget);
        if (audioEngine.isProcessorIntegrated() && outputBox.getSelectedId() > 1)
        {
            const auto outputIndex = outputBox.getSelectedId() - 2;
            if (juce::isPositiveAndBelow (outputIndex, (int) availablePlaybackChannels.size()))
            {
                const auto output = availablePlaybackChannels[(size_t) outputIndex];
                if (juce::isPositiveAndBelow (output, (int) processorTargetRoles.size())
                    && measurements::omnidirectionalPolicyForRole (
                           processorTargetRoles[(size_t) output]).preferLowFrequencyLevelCheck)
                    levelBandBox.setSelectedId (2, juce::dontSendNotification);
            }
        }
        updatePlayedLevel();
    };
    measureButton.onClick = [this]
    {
        if (captureActive) stopActiveAction(); else if (! levelCheckActive) beginCapture();
    };
    checkLevelsButton.onClick = [this]
    {
        if (levelCheckActive) stopActiveAction(); else if (! captureActive) beginLevelCheck();
    };
    clearCaptureButton.onClick = [this] { clearSelectedCapture(); };
    resultsControls.onShowPathSelection = [this] (bool forExport, juce::Component& target)
    {
        showResultPathSelectionMenu (forExport, target);
    };
    resultsControls.onExport = [this] (measurement_ui::MeasurementExportFormat format)
    {
        if (format == measurement_ui::MeasurementExportFormat::measurementSet)
            exportSelectedCaptureSet();
    };
    impulseWindowButton.onClick = [this] { openImpulseWindowSettings(); };
    loadMicrophoneCalibrationButton.onClick = [this] { beginLoadMicrophoneCalibration(); };
    clearMicrophoneCalibrationButton.onClick = [this] { clearMicrophoneCalibration(); };
    applyMicrophoneFrequencyResponseToggle.onClick = [this]
    {
        if (isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy())
        {
            updateMicrophoneCalibrationControls();
            return;
        }
        auto calibration = roomCorrectionWorkspace->microphoneCalibration();
        calibration.applyFrequencyResponse = applyMicrophoneFrequencyResponseToggle.getToggleState();
        // A physical offset is tied to the curve convention at 1 kHz.
        calibration.physicalCalibratorOffsetDb.reset();
        calibration.physicalCalibratorReferenceSpl.reset();
        calibration.physicalCalibratorMeasuredDbfs.reset();
        calibration.calibratedInputDeviceName.clear();
        calibration.calibratedPhysicalInputChannel = -1;
        publishMicrophoneCalibration (std::move (calibration),
                                      juce::String::fromUTF8 ("주파수 응답 보정 설정을 갱신했습니다."));
    };
    microphoneCurveConventionBox.onChange = [this]
    {
        if (isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy())
        {
            updateMicrophoneCalibrationControls();
            return;
        }
        auto calibration = roomCorrectionWorkspace->microphoneCalibration();
        const auto selectedConvention =
            microphoneCurveConventionBox.getSelectedId();
        if (! calibration.profile.has_value()
            || (selectedConvention != 1 && selectedConvention != 2))
        {
            updateMicrophoneCalibrationControls(); // Back to the meaning in use.
            return;
        }
        const auto wasAmbiguous = calibration.profile->conventionAmbiguous;
        calibration.profile->convention = selectedConvention == 2
            ? measurements::MicrophoneCalibrationCurveConvention::correctionToAdd
            : measurements::MicrophoneCalibrationCurveConvention::responseToSubtract;
        calibration.profile->conventionAmbiguous = false;
        if (wasAmbiguous)
        {
            calibration.applyFrequencyResponse = true;
            microphoneCalibrationLoadWarnings.clear();
        }
        calibration.physicalCalibratorOffsetDb.reset();
        calibration.physicalCalibratorReferenceSpl.reset();
        calibration.physicalCalibratorMeasuredDbfs.reset();
        calibration.calibratedInputDeviceName.clear();
        calibration.calibratedPhysicalInputChannel = -1;
        publishMicrophoneCalibration (std::move (calibration),
                                      wasAmbiguous
                                          ? juce::String::fromUTF8 ("곡선 의미를 확인했습니다. 주파수 응답 보정을 적용합니다.")
                                          : juce::String::fromUTF8 ("곡선 의미를 변경했습니다."));
    };
    measurementInputBox.onChange = [this]
    {
        if (isActionActive() || sharedSessionBusy || ! captureConfigurationEnabled || audioEngine.isMeasurementWorkflowBusy())
        {
            measurementInputBox.setSelectedId (selectedMicrophoneMenuId, juce::dontSendNotification);
            return;
        }
        selectedMicrophoneMenuId = measurementInputBox.getSelectedId();
        if (const auto input = getSelectedDiagnosticInputChannel(); input >= 0)
        {
            inputMemory.choose (inputDevice, { input, -1 });
            setMissingInput ({});
        }
        updateMeasurementInputIdentity (currentMicrophoneIdentity(), false);
        juce::String deviceName;
        auto physicalChannel = -1;
        if (isShowing() && ! audioEngine.isMeasurementWorkflowBusy())
            audioEngine.setLiveMonitorInputChannels (
                currentMicrophoneInput (deviceName, physicalChannel)
                    ? std::array<int, 2> { physicalChannel, -1 }
                    : std::array<int, 2> { -1, -1 });
        updateMicrophoneCalibrationControls();
        updateWorkflowHeader();
    };
    capturedChannelBox.onChange = [this]
    {
        previewPlot->requestPreserveViewForNextDataChange();
        if (const auto* record = selectedRecord())
            selectedPlotPathId = measurements::measurementPathStableId (
                { { measurements::MeasurementTargetDomain::hardwareOutput,
                    record->routingOutputIndex },
                  measurements::MeasurementReceiverRole::omnidirectionalMicrophone });
        validateInlineFeatureEditor();
        updateSummary();
        previewPlot->setSelectedSeriesId (selectedPlotPathId);
    };
    timingReferenceOutputBox.onChange = [this]
    {
        if (audioEngine.isProcessorIntegrated())
        {
            updateFixedTimingReference();
            return;
        }
        commitTimingReferenceDistance();
        timingReferenceOutputIndex = juce::jmax (-1, timingReferenceOutputBox.getSelectedId() - 2);
        loadTimingReferenceDistance();
        updateSummary();
    };
    timingReferenceDistanceEditor.onReturnKey = [this]
    {
        commitTimingReferenceDistance();
        updateSummary();
    };
    timingReferenceDistanceEditor.onFocusLost = [this]
    {
        commitTimingReferenceDistance();
        updateSummary();
    };
    previewModeBox.onChange = [this]
    {
        previewPlot->setMode (
            measurement_ui::MeasurementResultPlotComponent::modeFromComboId (
                previewModeBox.getSelectedId()));
    };
    smoothingBox.onChange = [this]
    {
        previewPlot->setMagnitudeSmoothing (
            smoothingModeFromComboId (smoothingBox.getSelectedId()));
    };
    previewPlot->setSelectedSeriesCallback ([this] (const juce::String& stableId)
    {
        if (selectedPlotPathId != stableId) invalidateInlineFeatureEditor();
        selectedPlotPathId = stableId;
        for (size_t index = 0; index < captures.size(); ++index)
        {
            const auto key = measurements::MeasurementPathKey {
                { measurements::MeasurementTargetDomain::hardwareOutput,
                  captures[index].routingOutputIndex },
                measurements::MeasurementReceiverRole::omnidirectionalMicrophone
            };
            if (measurements::measurementPathStableId (key) == stableId)
            {
                capturedChannelBox.setSelectedId ((int) index + 2);
                break;
            }
        }
    });
    previewPlot->setSeriesVisibilityCallback ([this] (const juce::String& stableId, bool visible)
    {
        for (const auto& path : resultSet().pathsInDisplayOrder())
            if (measurements::measurementPathStableId (path.key) == stableId)
            {
                if (path.visible == visible)
                    return;
                if (isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy()
                    || ! captureConfigurationEnabled)
                {
                    previewPlot->setSeriesVisible (stableId, path.visible);
                    return;
                }
                applyResultPathSelection ({ path.key }, false, visible);
                return;
            }
    });
    for (auto* button : { &refreshChannelsButton, &checkLevelsButton, &measureButton,
                          &clearCaptureButton,
                          &impulseWindowButton, &loadMicrophoneCalibrationButton,
                          &clearMicrophoneCalibrationButton })
        ui::styleSecondaryButton (*button);
    ui::stylePrimaryButton (measureButton);
    ui::styleDangerButton (clearCaptureButton);
    ui::styleDangerButton (clearMicrophoneCalibrationButton);
    ui::applyThemeRecursively (*this);
    ui::styleSingleLineNumericEditor (timingReferenceDistanceEditor);
    updateActionButtons();
    refreshChannelChoices();
    rebuildCapturesFromWorkspace();
    updateMicrophoneCalibrationControls();
    updateSummary();
}

OmnidirectionalMeasurementComponent::~OmnidirectionalMeasurementComponent()
{
    inlineFeatureHost.onStackChanged = {};
    inlineFeatureHost.invalidate();
    cancelPendingUpdate();
    ++selectedExportOperation;
    // A running WAV/JSON publication must finish before ThreadPool's bounded
    // destructor shutdown. The data-only job never waits on the message thread.
    selectedExportPool.removeAllJobs (true, -1);
    if (selectedExportLease) audioEngine.endMeasurementWorkflow (selectedExportLease.get());
    selectedExportLease.reset();
    selectedExportInFlight = false;
    roomCorrectionWorkspace->removeChangeListener (this);
    ++captureGeneration;
    if (captureActive || levelCheckActive)
        audioEngine.cancelMeasurementCapture (this);
    captureAnalysisPool.removeAllJobs (true, 5000);
    audioEngine.endMeasurementPostProcessing (this);
    releaseMeasurementWorkflow();
    ++calibrationLoadGeneration;
    calibrationLoadPool.removeAllJobs (true, 5000);
    ++targetSnapshotLoadGeneration;
    targetSnapshotLoadPool.removeAllJobs (true, 5000);
    commitTimingReferenceDistance();
    saveMeasurementPreferences();
    if (captureLockChanged != nullptr)
        captureLockChanged (false);
}

void OmnidirectionalMeasurementComponent::visibilityChanged()
{
    if (isShowing())
        syncAudioState();
    if (isShowing() && workspaceRefreshPending)
        triggerAsyncUpdate();
}

void OmnidirectionalMeasurementComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source != roomCorrectionWorkspace.get())
        return;

    workspaceRefreshPending = true;
    if (isShowing())
        triggerAsyncUpdate();
}

void OmnidirectionalMeasurementComponent::handleAsyncUpdate()
{
    if (! workspaceRefreshPending || ! isShowing())
        return;

    workspaceRefreshPending = false;
    refreshOutputRouting();
    rebuildCapturesFromWorkspace();
    for (auto& capture : captures)
    {
        const auto key = measurements::MeasurementPathKey {
            { measurements::MeasurementTargetDomain::hardwareOutput, capture.routingOutputIndex },
            measurements::MeasurementReceiverRole::omnidirectionalMicrophone
        };
        if (const auto* path = resultSet().findPath (key))
        {
            capture.visible = path->visible;
            capture.selectedForExport = path->selectedForExport;
            previewPlot->setSeriesVisible (measurements::measurementPathStableId (key), path->visible);
        }
    }
    updateMicrophoneCalibrationControls();
    updateSummary();
    if (! lastPreviewWorkspacePlotRevision.has_value()
        || *lastPreviewWorkspacePlotRevision != roomCorrectionWorkspace->plotRevision())
        updatePreview();
}

const measurements::MeasurementResultSet& OmnidirectionalMeasurementComponent::resultSet() const noexcept
{
    return roomCorrectionWorkspace->measurementResults();
}

bool OmnidirectionalMeasurementComponent::currentMicrophoneInput (juce::String& deviceName,
                                                                   int& physicalChannel) const
{
    deviceName.clear();
    physicalChannel = -1;
    const auto selectedIndex = measurementInputBox.getSelectedId() - 1;
    if (! juce::isPositiveAndBelow (selectedIndex, (int) activeInputPhysicalChannels.size()))
        return false;
    deviceName = audioEngine.measurementMicrophoneName();
    physicalChannel = activeInputPhysicalChannels[(size_t) selectedIndex];
    return deviceName.isNotEmpty() && physicalChannel >= 0 && audioEngine.measurementInputMask()[physicalChannel];
}

juce::String OmnidirectionalMeasurementComponent::currentMicrophoneIdentity() const
{
    juce::String inputDevice;
    auto physicalInput = -1;
    if (! currentMicrophoneInput (inputDevice, physicalInput)) return {};
    const auto endpoint = audioEngine.measurementMicrophoneId();
    const auto olderChannel = "|input:" + juce::String (physicalInput);
    if (endpoint.isNotEmpty()) return "Windows microphone|" + endpoint + olderChannel;
    const auto type = audioEngine.getDeviceManager().getCurrentAudioDeviceType() + "|";
    // Older versions wrote "|input:" and could name the output of a device pair. Accept that for
    // the first input seen with the project, so only a real microphone change counts. The present
    // form always names the microphone and has its own ending, so it never gets this exception.
    const auto& stored = roomCorrectionWorkspace->measurementInputIdentity();
    if (const auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice();
        stored == type + inputDevice + olderChannel || (device != nullptr && stored == type + device->getName() + olderChannel))
    {
        const auto generation = roomCorrectionWorkspace->replacementGeneration();
        if (legacyIdentityInput.isEmpty() || legacyIdentityGeneration != generation)
        {
            legacyIdentityInput = inputDevice;
            legacyIdentityGeneration = generation;
        }
        if (legacyIdentityInput == inputDevice)
            return stored;
    }
    return type + inputDevice + "|microphone-input:" + juce::String (physicalInput);
}

bool OmnidirectionalMeasurementComponent::updateMeasurementInputIdentity (
    const juce::String& identity, bool verification)
{
    if (roomCorrectionWorkspace == nullptr || identity.isEmpty()) return false;
    if (verification)
    {
        const auto& applied = roomCorrectionWorkspace->appliedSnapshot();
        if (identity != roomCorrectionWorkspace->measurementInputIdentity()
            || ! applied.has_value() || applied->measurementInputIdentity != identity)
        {
            showRefusal (juce::String::fromUTF8 ("마이크 입력이 적용된 측정 설정과 다릅니다. 검증 전에 이 입력으로 전체 시스템을 다시 측정하세요."));
            return false;
        }
        return true;
    }
    const auto changed = roomCorrectionWorkspace->measurementInputIdentity().isNotEmpty()
        && identity != roomCorrectionWorkspace->measurementInputIdentity();
    roomCorrectionWorkspace->setMeasurementInputIdentity (identity);
    if (changed)
    {
        rebuildCapturesFromWorkspace();
        summaryLabel.setText (
            juce::String::fromUTF8 ("마이크 입력이 바뀌었습니다. 저장 결과는 유지됩니다. 선택한 마이크 입력으로 모든 스피커/LFE 출력을 다시 측정하세요."),
            juce::dontSendNotification);
    }
    return true;
}

void OmnidirectionalMeasurementComponent::beginLoadMicrophoneCalibration()
{
    if (calibrationLoadActive)
        return;
    if (isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy())
    {
        microphoneCalibrationStatusLabel.setText (
            juce::String::fromUTF8 ("측정 중에는 마이크 주파수 응답 보정을 바꿀 수 없습니다."),
            juce::dontSendNotification);
        return;
    }

    microphoneCalibrationChooser = std::make_unique<juce::FileChooser> (
        juce::String::fromUTF8 ("마이크 보정 불러오기"), appStateStore.getSharedMicCalibrationDirectory(), "*.cal;*.txt;*.csv;*.frd");
    const auto chooserCaptureGeneration = captureGeneration;
    const auto chooserSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> safeThis (this);
    microphoneCalibrationChooser->launchAsync (juce::FileBrowserComponent::openMode
                                                    | juce::FileBrowserComponent::canSelectFiles,
                                                [safeThis,
                                                 chooserCaptureGeneration,
                                                 chooserSessionGeneration] (const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        const auto file = chooser.getResult();
        safeThis->microphoneCalibrationChooser.reset();
        if (file == juce::File())
            return;
        if (safeThis->isActionActive()
            || safeThis->sharedSessionBusy
            || safeThis->audioEngine.isMeasurementWorkflowBusy()
            || safeThis->captureGeneration != chooserCaptureGeneration
            || safeThis->audioEngine.getMeasurementSessionGeneration() != chooserSessionGeneration)
        {
            safeThis->microphoneCalibrationStatusLabel.setText (
                juce::String::fromUTF8 ("측정이 시작되어 마이크 주파수 응답 보정을 불러오지 않았습니다."),
                juce::dontSendNotification);
            return;
        }

        safeThis->calibrationLoadActive = true;
        const auto generation = ++safeThis->calibrationLoadGeneration;
        safeThis->calibrationLoadCaptureGeneration = safeThis->captureGeneration;
        safeThis->calibrationLoadSessionGeneration = safeThis->audioEngine.getMeasurementSessionGeneration();
        safeThis->microphoneCalibrationLoadWarnings.clear();
        safeThis->microphoneCalibrationStatusLabel.setText (juce::String::fromUTF8 ("불러오는 중: ") + file.getFileName() + "...",
                                                             juce::dontSendNotification);
        safeThis->updateMicrophoneCalibrationControls();
        safeThis->updateActionButtons();
        safeThis->calibrationLoadPool.addJob (new CalibrationLoadJob (safeThis, generation, file), true);
    });
}

void OmnidirectionalMeasurementComponent::installMicrophoneCalibrationLoad (
    int generation, measurements::MicrophoneCalibrationLoadResult result)
{
    if (generation != calibrationLoadGeneration)
        return;

    calibrationLoadActive = false;
    if (isActionActive()
        || sharedSessionBusy
        || audioEngine.isMeasurementWorkflowBusy()
        || captureGeneration != calibrationLoadCaptureGeneration
        || audioEngine.getMeasurementSessionGeneration() != calibrationLoadSessionGeneration)
    {
        updateMicrophoneCalibrationControls();
        updateActionButtons();
        microphoneCalibrationStatusLabel.setText (
            juce::String::fromUTF8 ("측정이 시작되어 마이크 주파수 응답 보정을 적용하지 않았습니다."),
            juce::dontSendNotification);
        return;
    }
    const auto kept = roomCorrectionWorkspace->microphoneCalibration().profile.has_value()
        ? juce::String::fromUTF8 (" 기존 보정은 그대로 사용합니다.") : juce::String();
    if (! result)
    {
        updateMicrophoneCalibrationControls();
        updateActionButtons();
        microphoneCalibrationStatusLabel.setText (juce::String::fromUTF8 ("보정 파일을 불러오지 못했습니다: ") + result.error + kept,
                                                   juce::dontSendNotification);
        return;
    }
    if (result.profile->points.size() < 2)
    {
        updateMicrophoneCalibrationControls();
        updateActionButtons();
        microphoneCalibrationStatusLabel.setText (
            juce::String::fromUTF8 ("이 파일에는 주파수 응답이 없습니다. 측정점이 2개 이상인 보정 파일을 선택하세요.") + kept,
            juce::dontSendNotification);
        return;
    }

    microphoneCalibrationLoadWarnings = result.warnings.joinIntoString (" ");
    measurements::MicrophoneCalibrationState calibration;
    calibration.profile = std::move (result.profile);
    calibration.applyFrequencyResponse = calibration.profile->points.size() >= 2
                                      && ! calibration.profile->conventionAmbiguous;
    calibration.applySpl = false;
    if (calibration.profile->fileSplOffsetDb().has_value())
    {
        if (microphoneCalibrationLoadWarnings.isNotEmpty())
            microphoneCalibrationLoadWarnings << " ";
        microphoneCalibrationLoadWarnings
            << juce::String::fromUTF8 ("호환성을 위해 주파수 응답 외 메타데이터를 읽었지만 적용하지 않습니다.");
    }
    microphoneCurveConventionBox.setSelectedId (
        calibration.profile->conventionAmbiguous
            ? 3
            : calibration.profile->convention == measurements::MicrophoneCalibrationCurveConvention::correctionToAdd ? 2 : 1,
        juce::dontSendNotification);
    if (calibration.profile->conventionAmbiguous)
    {
        if (microphoneCalibrationLoadWarnings.isNotEmpty())
            microphoneCalibrationLoadWarnings << " ";
        microphoneCalibrationLoadWarnings
            << juce::String::fromUTF8 ("곡선 의미를 확인할 때까지 주파수 응답 보정은 꺼져 있습니다.");
    }
    publishMicrophoneCalibration (std::move (calibration), juce::String::fromUTF8 ("마이크 보정을 불러왔습니다."));
    updateActionButtons();
}

void OmnidirectionalMeasurementComponent::clearMicrophoneCalibration()
{
    if (isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy())
    {
        updateMicrophoneCalibrationControls();
        microphoneCalibrationStatusLabel.setText (
            juce::String::fromUTF8 ("측정 중에는 마이크 주파수 응답 보정을 지울 수 없습니다."),
            juce::dontSendNotification);
        return;
    }

    ++calibrationLoadGeneration;
    calibrationLoadPool.removeAllJobs (false, 0);
    calibrationLoadActive = false;
    microphoneCalibrationLoadWarnings.clear();
    publishMicrophoneCalibration ({}, juce::String::fromUTF8 ("마이크 보정을 지웠습니다."));
}

void OmnidirectionalMeasurementComponent::publishMicrophoneCalibration (
    measurements::MicrophoneCalibrationState calibration, const juce::String& successMessage)
{
    calibration.applySpl = false;
    juce::String error;
    if (! roomCorrectionWorkspace->setMicrophoneCalibration (std::move (calibration), error))
    {
        updateMicrophoneCalibrationControls();
        microphoneCalibrationStatusLabel.setText (juce::String::fromUTF8 ("마이크 보정을 적용하지 못했습니다: ") + error,
                                                   juce::dontSendNotification);
        return;
    }

    if (successMessage.isNotEmpty())
        microphoneCalibrationStatusLabel.setText (successMessage, juce::dontSendNotification);
    updateMicrophoneCalibrationControls();
}

void OmnidirectionalMeasurementComponent::updateMicrophoneCalibrationControls()
{
    const auto& calibration = roomCorrectionWorkspace->microphoneCalibration();
    const auto hasProfile = calibration.profile.has_value();
    const auto hasFr = hasProfile && calibration.profile->points.size() >= 2;
    const auto ambiguousFr = hasFr && calibration.profile->conventionAmbiguous;
    const auto interactionEnabled = ! captureActive && ! levelCheckActive && ! calibrationLoadActive
                                && ! sharedSessionBusy;

    loadMicrophoneCalibrationButton.setEnabled (interactionEnabled);
    clearMicrophoneCalibrationButton.setEnabled (interactionEnabled && hasProfile);
    microphoneCurveConventionBox.setVisible (hasFr);
    microphoneCurveConventionBox.setEnabled (interactionEnabled && hasFr);
    // A disabled JUCE button keeps its old tick, so enable it for the change.
    applyMicrophoneFrequencyResponseToggle.setEnabled (true);
    applyMicrophoneFrequencyResponseToggle.setToggleState (calibration.applyFrequencyResponse,
                                                            juce::dontSendNotification);
    applyMicrophoneFrequencyResponseToggle.setEnabled (interactionEnabled && hasFr && ! ambiguousFr);
    if (hasProfile)
        microphoneCurveConventionBox.setSelectedId (
            ambiguousFr ? 3 : calibration.profile->convention == measurements::MicrophoneCalibrationCurveConvention::correctionToAdd ? 2 : 1,
            juce::dontSendNotification);

    if (calibrationLoadActive) return;
    juce::String status;
    if (hasProfile)
    {
        status = calibration.profile->sourceFormat.isNotEmpty()
            ? calibration.profile->sourceFormat : juce::String (juce::String::fromUTF8 ("마이크 주파수 응답 보정"));
        status << ": " << calibration.profile->points.size() << juce::String::fromUTF8 ("개 주파수 응답 지점");
        if (calibration.profile->serialNumber.isNotEmpty())
            status << ", S/N " << calibration.profile->serialNumber;
        status << "  FR: " << (ambiguousFr ? juce::String::fromUTF8 ("곡선 의미를 선택하세요.") : calibration.applyFrequencyResponse ? juce::String::fromUTF8 ("적용됨.") : juce::String::fromUTF8 ("꺼짐."));
        if (calibration.profile->phaseAvailable) status << juce::String::fromUTF8 ("  위상 정보는 읽지만 적용하지 않습니다.");
    }
    else status = juce::String::fromUTF8 ("마이크 주파수 응답 보정 파일 (.cal, .txt, .csv, .frd)을 불러오세요.");
    if (microphoneCalibrationLoadWarnings.isNotEmpty()) status << "  " << microphoneCalibrationLoadWarnings;
    microphoneCalibrationStatusLabel.setText (status, juce::dontSendNotification);
}

measurements::ResolvedMeasurementSweep OmnidirectionalMeasurementComponent::resolveCurrentSweep (
    double sampleRate) const
{
    const auto processing = measurements::makeOmnidirectionalProcessingOptions (
        sampleRate, sweepStartSlider.getValue());
    return measurements::resolveMeasurementSweep (
        measurements::MeasurementDomain::omnidirectional,
        { sweepStartSlider.getValue(), sweepEndSlider.getValue() },
        sampleRate,
        durationSlider.getValue(),
        256,
        juce::jmax (0, processing.outputLength - processing.preRollSamples));
}

void OmnidirectionalMeasurementComponent::saveMeasurementPreferences() const
{
    auto preferences = appStateStore.loadMeasurementPreferences();
    preferences.omnidirectionalSweepStartHz = sweepStartSlider.getValue();
    preferences.omnidirectionalSweepEndHz = sweepEndSlider.getValue();
    appStateStore.saveMeasurementPreferences (preferences);
}

void OmnidirectionalMeasurementComponent::loadTimingReferenceDistance()
{
    const auto distance = currentTimingReferenceDistanceMetres();
    timingReferenceDistanceEditor.setText (
        distance.has_value() ? ui::formatNumericEditorValue (*distance) : juce::String(),
        false);
    timingReferenceDistanceEditor.setEnabled (
        timingReferenceOutputIndex >= 0 && captureConfigurationEnabled && ! sharedSessionBusy
        && ! captureActive && ! levelCheckActive);
    timingReferenceDistanceEditor.removeColour (juce::TextEditor::outlineColourId);
}

bool OmnidirectionalMeasurementComponent::commitTimingReferenceDistance()
{
    if (timingReferenceOutputIndex < 0)
        return true;

    auto preferences = appStateStore.loadMeasurementPreferences();
    const auto text = timingReferenceDistanceEditor.getText().trim();
    if (text.isEmpty())
    {
        preferences.timingReferenceDistancesMetres.erase (timingReferenceOutputIndex);
        appStateStore.saveMeasurementPreferences (preferences);
        timingReferenceDistanceEditor.removeColour (juce::TextEditor::outlineColourId);
        return true;
    }

    const auto utf8 = text.toRawUTF8();
    char* end = nullptr;
    const auto value = std::strtod (utf8, &end);
    if (end == utf8 || *end != '\0' || ! std::isfinite (value)
        || value < 0.0 || value > 10000.0)
    {
        timingReferenceDistanceEditor.setColour (
            juce::TextEditor::outlineColourId, juce::Colour (0xffb24a43));
        return false;
    }

    preferences.timingReferenceDistancesMetres[timingReferenceOutputIndex] = value;
    appStateStore.saveMeasurementPreferences (preferences);
    timingReferenceDistanceEditor.setText (
        ui::formatNumericEditorValue (value), juce::dontSendNotification);
    timingReferenceDistanceEditor.removeColour (juce::TextEditor::outlineColourId);
    return true;
}

std::optional<double> OmnidirectionalMeasurementComponent::currentTimingReferenceDistanceMetres() const
{
    if (timingReferenceOutputIndex < 0)
        return std::nullopt;
    const auto preferences = appStateStore.loadMeasurementPreferences();
    const auto found = preferences.timingReferenceDistancesMetres.find (
        timingReferenceOutputIndex);
    return found != preferences.timingReferenceDistancesMetres.end()
        ? std::optional<double> { found->second } : std::nullopt;
}

void OmnidirectionalMeasurementComponent::setCorrectionDesignHandoff (
    std::function<void(const measurement_ui::MeasurementHandoffIdentity&)> requested, std::function<bool()> blocked)
{
    correctionDesignRequested = std::move (requested);
    correctionDesignBlocked = std::move (blocked);
    if (isShowing()) resultHandoff.setState (readResultHandoff());
}

measurement_ui::MeasurementResultHandoffState OmnidirectionalMeasurementComponent::readResultHandoff() const
{
    const bool blocked = isActionActive() || captureAnalysisInFlight || calibrationLoadActive || targetSnapshotLoadActive
        || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy()
        || (correctionDesignBlocked && correctionDesignBlocked());
    return measurement_ui::observeRcHandoff (*roomCorrectionWorkspace, bool (correctionDesignRequested), blocked);
}

int OmnidirectionalMeasurementComponent::resultsCardHeight (int totalWidth) const
{
    const auto cardWidth = totalWidth;
    return resultsCardHeightForWidth (cardWidth) + 12 + resultHandoff.preferredHeight (juce::jmax (0, cardWidth - 36));
}

int OmnidirectionalMeasurementComponent::fullCaptureCardHeight (int cardWidth) const
{
    return captureCardHeight (cardWidth) + (audioEngine.isProcessorIntegrated() ? verificationControlsHeight : 0)
        + measurementOutputTilesHeight (cardWidth) + playedLevelHeight (cardWidth) + 8;
}

int OmnidirectionalMeasurementComponent::playedLevelHeight (int cardWidth) const
{
    const auto border = playedLevelLabel.getBorderSize();
    return juce::jmax (44, border.getTopAndBottom() + (int) std::ceil (ui::calculateTextHeight (
        playedLevelLabel.getText(), (float) juce::jmax (100, cardWidth - 36 - border.getLeftAndRight()),
        playedLevelLabel.getFont(), ui::textColour())));
}

// Tells what the sweep plays. Listening volume and output hold do not apply to it.
void OmnidirectionalMeasurementComponent::updatePlayedLevel()
{
    std::vector<int> outputs;
    if (audioEngine.isProcessorIntegrated())
        outputs = selectedMeasurementOutputs;
    else if (const auto index = outputBox.getSelectedId() - 1; juce::isPositiveAndBelow (index, (int) availablePlaybackChannels.size()))
        outputs.push_back (availablePlaybackChannels[(size_t) index]);
    if (timingReferenceOutputIndex >= 0) outputs.push_back (timingReferenceOutputIndex); // It plays the markers.
    double lowest = 0.0, highest = 0.0;
    for (size_t i = 0; i < outputs.size(); ++i)
    {
        const auto trim = audioEngine.getMeasurementChannelTrimDb (outputs[i]);
        lowest = i == 0 ? trim : juce::jmin (lowest, trim);
        highest = i == 0 ? trim : juce::jmax (highest, trim);
    }
    auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice();
    const auto rate = device != nullptr ? device->getCurrentSampleRate() : 0.0;
    const auto sweep = resolveCurrentSweep (rate > 0.0 ? rate : 48000.0);
    const auto gain = gainSlider.getValue();
    auto text = juce::String::fromUTF8 ("측정음은 청취 볼륨과 출력 보류를 무시합니다.\n출력별 레벨 보정 포함 ")
        + juce::String (gain + lowest, 1) + (lowest == highest ? juce::String() : " ~ " + juce::String (gain + highest, 1)) + " dBFS";
    if (sweep.valid)
        text << juce::String::fromUTF8 (" · 실제 대역 ") << juce::String (sweep.definition.startHz, 0) << "~"
             << juce::String (sweep.definition.endHz, 0) << " Hz";
    const auto clock = audioEngine.separateClockNotice();
    if (clock.isNotEmpty()) text << "\n" << clock;
    if (playedLevelLabel.getText() == text) return;
    const auto before = playedLevelHeight (juce::jmax (0, getWidth() - 8));
    playedLevelLabel.setText (text, juce::dontSendNotification);
    playedLevelLabel.setTooltip (text);
    if (getWidth() > 0 && before != playedLevelHeight (getWidth() - 8))
    {
        resized();
        if (onPreferredHeightChanged) onPreferredHeightChanged();
    }
}

void OmnidirectionalMeasurementComponent::setMissingInput (const juce::String& message)
{
    // A refusal for an input that is available again is no longer true.
    if (missingInput != message && missingInput.isNotEmpty() && workflowProblem == missingInput) workflowProblem.clear();
    missingInput = message;
}

void OmnidirectionalMeasurementComponent::showRefusal (const juce::String& message)
{
    workflowProblem = message;
    summaryLabel.setText (message, juce::dontSendNotification);
    updateWorkflowHeader();
}

int OmnidirectionalMeasurementComponent::getPreferredContentHeight (int width) const noexcept
{
    if (inlineFeatureHost.active())
    {
        if (auto* viewport = findParentComponentOfClass<juce::Viewport>())
            return juce::jmax (1, viewport->getMaximumVisibleHeight());
        return 720;
    }
    const auto availableWidth = juce::jmax (0, width - 8);
    const auto cardWidth = availableWidth;
    return 8 + workflowHeader.preferredHeight (availableWidth) + cardGap
             + measurement_ui::MeasurementWorkspaceLayout::preferredHeight (
                   availableWidth,
                   fullCaptureCardHeight (cardWidth),
                   resultsCardHeight (availableWidth),
                   measurement_ui::MeasurementWorkspaceLayout::preferredLiveMonitorHeight,
                   previewCardHeight,
                   cardGap,
                   minimumOmniCardWidth);
}

void OmnidirectionalMeasurementComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour());
    for (const auto& card : { captureCard, resultsCard, previewCard })
        ui::paintCard (g, card, (float) cardCorner);
}

void OmnidirectionalMeasurementComponent::resized()
{
    if (inlineFeatureHost.active())
    {
        inlineFeatureHost.setBounds (getLocalBounds());
        inlineFeatureHost.toFront (false);
        return;
    }
    auto area = getLocalBounds().reduced (4);
    workflowHeader.setBounds (area.removeFromTop (workflowHeader.preferredHeight (area.getWidth())));
    area.removeFromTop (cardGap);
    const auto cardWidth = area.getWidth();
    // Standalone Measurements has one more output-routing row than the
    // processor-integrated view, so reserve enough height for both paths.
    const auto workspace = measurement_ui::MeasurementWorkspaceLayout::calculate (
        area, fullCaptureCardHeight (cardWidth), resultsCardHeight (area.getWidth()),
        measurement_ui::MeasurementWorkspaceLayout::preferredLiveMonitorHeight, cardGap, minimumOmniCardWidth);
    captureCard = workspace.captureCard;
    resultsCard = workspace.resultsCard;
    previewCard = workspace.previewCard;
    liveMonitor->setBounds (workspace.liveMonitor);

    auto capture = captureCard.reduced (18);
    captureTitle.setBounds (capture.removeFromTop (28));
    capture.removeFromTop (8);
    if (audioEngine.isProcessorIntegrated())
    {
        auto targets = capture.removeFromTop (measurementOutputTilesHeight (captureCard.getWidth()));
        measurementOutputsTitle.setBounds (targets.removeFromTop (26));
        targets.removeFromTop (6);
        const auto columns = juce::jmax (1, targets.getWidth() / 170);
        const auto rows = juce::jmax (1, ((int) measurementOutputTiles.size() + columns - 1) / columns);
        const auto tileWidth = targets.getWidth() / columns;
        const auto tiles = targets.removeFromTop (rows * 38);
        for (int i = 0; i < (int) measurementOutputTiles.size(); ++i)
            measurementOutputTiles[(size_t) i]->setBounds (
                tiles.getX() + (i % columns) * tileWidth, tiles.getY() + (i / columns) * 38,
                tileWidth - 8, 32);
        measurementOutputsHint.setBounds (targets.removeFromTop (44));
    }
    const bool split = cardWidth >= splitCaptureWidth;
    auto connectionRows = capture;
    auto sweepRows = capture;
    if (split)
    {
        constexpr int gutter = 24;
        connectionRows = sweepRows.removeFromLeft ((capture.getWidth() - gutter) / 2);
        sweepRows.removeFromLeft (gutter);
    }
    else
    {
        sweepRows.removeFromTop (connectionRowsHeight);
    }
    auto layoutCaptureRow = [&] (juce::Rectangle<int>& rows, juce::Label& label, juce::Component& control, juce::Component* trailing = nullptr)
    {
        auto row = rows.removeFromTop (rowHeight);
        label.setBounds (row.removeFromLeft (150));
        if (trailing != nullptr)
        {
            auto tail = row.removeFromRight (86);
            row.removeFromRight (8);
            trailing->setBounds (tail);
        }
        control.setBounds (row);
        rows.removeFromTop (8);
    };
    layoutCaptureRow (connectionRows, outputLabel, outputBox, &refreshChannelsButton);
    microphoneSelector.setBounds (connectionRows.removeFromTop (measurement_ui::MeasurementMicrophoneSelector::preferredHeight));
    connectionRows.removeFromTop (8);
    if (audioEngine.isProcessorIntegrated())
        layoutCaptureRow (connectionRows, targetOutputLabel, measurementTargetsButton);
    else
        layoutCaptureRow (connectionRows, targetOutputLabel, targetOutputBox);
    layoutCaptureRow (connectionRows, measurementInputLabel, measurementInputBox);
    layoutCaptureRow (connectionRows, timingReferenceOutputLabel, timingReferenceOutputBox);
    layoutCaptureRow (connectionRows, timingReferenceDistanceLabel, timingReferenceDistanceEditor);
    sweepRangeLabel.setText (juce::String::fromUTF8 (split ? "스윕 시작" : "스윕 범위"), juce::dontSendNotification);
    sweepRangeToLabel.setText (juce::String::fromUTF8 (split ? "스윕 끝" : "~"), juce::dontSendNotification);
    sweepRangeToLabel.setJustificationType (split ? juce::Justification::centredLeft : juce::Justification::centred);
    if (split)
    {
        layoutCaptureRow (sweepRows, sweepRangeLabel, sweepStartSlider);
        layoutCaptureRow (sweepRows, sweepRangeToLabel, sweepEndSlider);
    }
    else
    {
        auto rangeRow = sweepRows.removeFromTop (rowHeight);
        sweepRangeLabel.setBounds (rangeRow.removeFromLeft (150));
        sweepStartSlider.setBounds (rangeRow.removeFromLeft (juce::jmax (0, (rangeRow.getWidth() - 40) / 2)));
        sweepRangeToLabel.setBounds (rangeRow.removeFromLeft (40));
        sweepEndSlider.setBounds (rangeRow);
        sweepRows.removeFromTop (8);
    }
    layoutCaptureRow (sweepRows, durationLabel, durationSlider);
    layoutCaptureRow (sweepRows, gainLabel, gainSlider);
    {auto gainArea=gainSlider.getBounds();channelLevelsButton.setBounds(gainArea.removeFromRight(132));gainArea.removeFromRight(6);gainSlider.setBounds(gainArea);}
    layoutCaptureRow (sweepRows, levelBandLabel, levelBandBox);
    if (audioEngine.isProcessorIntegrated())
    {
        layoutCaptureRow (sweepRows, verificationInputLabel, verificationInputBox);
        verificationLevelNote.setBounds (sweepRows.removeFromTop (42));
        sweepRows.removeFromTop (8);
    }
    capture.setTop (juce::jmax (connectionRows.getY(), sweepRows.getY()));
    captureActionsTitle.setBounds(capture.removeFromTop(28));capture.removeFromTop(8);
    playedLevelLabel.setBounds (capture.removeFromTop (playedLevelHeight (cardWidth)));
    capture.removeFromTop (8);
    const auto action=measurement_ui::MeasurementActionPairLayout::calculate(capture.removeFromTop(measurement_ui::MeasurementActionPairLayout::preferredHeight(capture.getWidth())));
    measureButton.setBounds(action.primary);checkLevelsButton.setBounds(action.secondary);
    capture.removeFromTop(10);captureActionStatus.setBounds(capture.removeFromTop(96));

    auto results = resultsCard.reduced (18);
    resultsTitle.setBounds (results.removeFromTop (28));
    results.removeFromTop (8);
    resultHandoff.setBounds (results.removeFromTop (resultHandoff.preferredHeight (results.getWidth())));
    results.removeFromTop (12);
    const auto exportControlsHeight =
        measurement_ui::MeasurementResultsControls::preferredHeightFor (results.getWidth());
    resultsControls.setBounds (results.removeFromTop (exportControlsHeight));
    results.removeFromTop (16);
    auto layoutResultsRow = [&] (juce::Label& label, juce::Component& control)
    {
        auto row = results.removeFromTop (rowHeight);
        label.setBounds (row.removeFromLeft (140));
        control.setBounds (row);
        results.removeFromTop (8);
    };
    layoutResultsRow (capturedChannelLabel, capturedChannelBox);
    auto resultActions = results.removeFromTop (34);
    clearCaptureButton.setBounds (resultActions.removeFromLeft (140));
    results.removeFromTop (16);
    microphoneCalibrationTitle.setBounds (results.removeFromTop (26));
    results.removeFromTop (6);
    auto calibrationFileActions = results.removeFromTop (32);
    loadMicrophoneCalibrationButton.setBounds (calibrationFileActions.removeFromLeft (
        juce::jmax (220, calibrationFileActions.getWidth() * 2 / 3)));
    calibrationFileActions.removeFromLeft (16);
    clearMicrophoneCalibrationButton.setBounds (calibrationFileActions);
    results.removeFromTop (10);
    microphoneCalibrationStatusLabel.setBounds (results.removeFromTop (52));
    results.removeFromTop (10);
    applyMicrophoneFrequencyResponseToggle.setBounds (results.removeFromTop (28));
    results.removeFromTop (8);
    auto conventionRow = results.removeFromTop (30);
    microphoneCurveConventionBox.setBounds (conventionRow);
    results.removeFromTop (8);
    auto preview = previewCard.reduced (18);
    const auto separateControlsRow =
        measurement_ui::MeasurementPreviewHeaderLayout::usesSeparateControlsRow (preview.getWidth());
    const auto separateContextRow =
        measurement_ui::MeasurementPreviewHeaderLayout::usesSeparateContextRow (preview.getWidth());
    auto previewHeader = preview.removeFromTop (
        measurement_ui::MeasurementPreviewHeaderLayout::heightFor (preview.getWidth()));
    auto firstHeaderRow = previewHeader.removeFromTop (30);
    previewTitle.setBounds (firstHeaderRow.removeFromLeft (180));
    previewModeLabel.setBounds (firstHeaderRow.removeFromLeft (70));
    previewModeBox.setBounds (firstHeaderRow.removeFromLeft (130));
    if (separateControlsRow)
    {
        previewHeader.removeFromTop (8);
        auto controlsRow = previewHeader.removeFromTop (30);
        smoothingLabel.setBounds (controlsRow.removeFromLeft (80));
        smoothingBox.setBounds (controlsRow.removeFromLeft (130));
        controlsRow.removeFromLeft (10);
        impulseWindowButton.setBounds (controlsRow.removeFromLeft (100));

        previewHeader.removeFromTop (8);
        auto contextRow = previewHeader.removeFromTop (30);
        arrivalMethodLabel.setBounds (contextRow.removeFromLeft (120));
        arrivalMethodBox.setBounds (contextRow.removeFromLeft (240));
    }
    else
    {
        firstHeaderRow.removeFromLeft (12);
        smoothingLabel.setBounds (firstHeaderRow.removeFromLeft (80));
        smoothingBox.setBounds (firstHeaderRow.removeFromLeft (130));
        firstHeaderRow.removeFromLeft (10);
        impulseWindowButton.setBounds (firstHeaderRow.removeFromLeft (100));
        if (separateContextRow)
        {
            previewHeader.removeFromTop (8);
            auto contextRow = previewHeader.removeFromTop (30);
            arrivalMethodLabel.setBounds (contextRow.removeFromLeft (120));
            arrivalMethodBox.setBounds (contextRow.removeFromLeft (240));
        }
        else
        {
            firstHeaderRow.removeFromLeft (12);
            arrivalMethodLabel.setBounds (firstHeaderRow.removeFromLeft (110));
            arrivalMethodBox.setBounds (firstHeaderRow.removeFromLeft (220));
        }
    }
    preview.removeFromTop (8);
    if (preview.getWidth() < 900)
    {
        auto summary = preview.removeFromBottom (190);
        preview.removeFromBottom (12);
        previewPlot->setBounds (preview);
        summaryLabel.setBounds (summary);
    }
    else
    {
        auto summary = preview.removeFromRight (juce::jmax (360, preview.getWidth() / 3));
        preview.removeFromRight (12);
        previewPlot->setBounds (preview);
        summaryLabel.setBounds (summary);
    }
}

bool OmnidirectionalMeasurementComponent::refreshChannelChoices()
{
    return refreshChannelChoicesInternal (true);
}

bool OmnidirectionalMeasurementComponent::isMeasurementOutputSelectionLocked() const noexcept
{
    return ! captureConfigurationEnabled || sharedSessionBusy || isActionActive()
        || captureAnalysisInFlight || calibrationLoadActive || audioEngine.isMeasurementWorkflowBusy();
}

void OmnidirectionalMeasurementComponent::toggleMeasurementOutputSelection (int output)
{
    const auto selected = std::find (selectedMeasurementOutputs.begin(), selectedMeasurementOutputs.end(), output)
        != selectedMeasurementOutputs.end();
    selectMeasurementOutput (output, ! selected);
}

int OmnidirectionalMeasurementComponent::measurementOutputTilesHeight (int width) const noexcept
{
    if (! audioEngine.isProcessorIntegrated()) return 0;
    const auto columns = juce::jmax (1, juce::jmax (0, width - 36) / 170);
    const auto rows = juce::jmax (1, ((int) measurementOutputTiles.size() + columns - 1) / columns);
    return 26 + 6 + rows * 38 + 44 + 8;
}

void OmnidirectionalMeasurementComponent::rebuildMeasurementOutputTiles()
{
    if (! audioEngine.isProcessorIntegrated()) return;
    const auto eligible = eligibleMeasurementOutputs();
    if (eligible != measurementOutputTileIndices)
    {
        measurementOutputTiles.clear();
        measurementOutputTileIndices = eligible;
        for (const auto output : eligible)
        {
            auto tile = std::make_unique<MeasurementOutputSelectionButton>();
            tile->setClickingTogglesState (true);
            tile->setComponentID ("rcMeasurementOutput" + juce::String (output + 1));
            tile->onClick = [this, output, button = tile.get()]
                { selectMeasurementOutput (output, button->getToggleState()); };
            addAndMakeVisible (*tile);
            measurementOutputTiles.push_back (std::move (tile));
        }
        resized();
        if (onPreferredHeightChanged) onPreferredHeightChanged();
    }
    for (size_t i = 0; i < measurementOutputTiles.size(); ++i)
    {
        const auto output = measurementOutputTileIndices[i];
        auto& tile = *measurementOutputTiles[i];
        tile.setButtonText (outputDisplayLabel (output, processorTargetRoles[(size_t) output]));
        tile.setToggleState (std::find (selectedMeasurementOutputs.begin(), selectedMeasurementOutputs.end(), output)
                             != selectedMeasurementOutputs.end(), juce::dontSendNotification);
        tile.setEnabled (! isMeasurementOutputSelectionLocked());
        tile.setTooltip (outputNeedsMeasurement (output)
            ? juce::String::fromUTF8 ("이 출력을 측정 대상으로 선택합니다. 호환되는 측정이 필요합니다.")
            : juce::String::fromUTF8 ("이 출력을 측정 대상으로 선택하고 저장된 응답을 엽니다."));
    }
}

void OmnidirectionalMeasurementComponent::selectMeasurementOutput (int output, bool selected)
{
    if (isMeasurementOutputSelectionLocked()) return;
    const auto eligible = eligibleMeasurementOutputs();
    if (std::find (eligible.begin(), eligible.end(), output) == eligible.end()) return;
    const auto found = std::find (selectedMeasurementOutputs.begin(), selectedMeasurementOutputs.end(), output);
    if (selected && found == selectedMeasurementOutputs.end()) selectedMeasurementOutputs.push_back (output);
    else if (! selected && found != selectedMeasurementOutputs.end()) selectedMeasurementOutputs.erase (found);
    std::sort (selectedMeasurementOutputs.begin(), selectedMeasurementOutputs.end());
    measurementTargetsInitialised = true;
    const auto playback = std::find (availablePlaybackChannels.begin(), availablePlaybackChannels.end(), output);
    if (playback != availablePlaybackChannels.end())
        outputBox.setSelectedId ((int) std::distance (availablePlaybackChannels.begin(), playback) + 2);
    for (size_t i = 0; i < captures.size(); ++i)
        if (captures[i].routingOutputIndex == output)
        {
            capturedChannelBox.setSelectedId ((int) i + 2, juce::sendNotificationSync);
            break;
        }
    updateMeasurementTargetButton();
}

std::vector<int> OmnidirectionalMeasurementComponent::eligibleMeasurementOutputs() const
{
    std::vector<int> outputs;
    for (int output = 0; output < (int) processorTargetRoles.size(); ++output)
        if (processorTargetRoles[(size_t) output] == OutputRole::speaker
            || processorTargetRoles[(size_t) output] == OutputRole::lfe)
            outputs.push_back (output);
    return outputs;
}

bool OmnidirectionalMeasurementComponent::captureTopologyIsStale (const CaptureRecord& capture) const
{
    return ! juce::isPositiveAndBelow (capture.routingOutputIndex, processorTargetOutputCount)
        || capture.capturedOutputChannelCount != processorTargetOutputCount
        || capture.capturedOutputRoles != processorTargetRoles
        || (audioEngine.processorResponseCalibrationIdentityProvider && !measurements::responseCalibrationMatches(
                capture.responseCalibrationIdentity,audioEngine.processorResponseCalibrationIdentityProvider()))
        || (audioEngine.isProcessorIntegrated()
            && capture.capturedTopologyIdentifier != audioEngine.getProcessorOutputTopologyIdentifier());
}

bool OmnidirectionalMeasurementComponent::outputNeedsMeasurement (int output) const
{
    const auto* path = resultSet().findPath ({
        { measurements::MeasurementTargetDomain::hardwareOutput, output },
        measurements::MeasurementReceiverRole::omnidirectionalMicrophone });
    if (path == nullptr || path->impulseSamples.empty()
        || ! usableTimingForOutput (path->acousticTiming, path->outputRole)
        || path->acousticTiming.referenceOutputIndex != timingReferenceOutputIndex
        || path->capturedOutputChannelCount != processorTargetOutputCount
        || path->capturedOutputRoles != processorTargetRoles
        || path->measurementPositionId != roomCorrectionWorkspace->measurementPositionId()
        || (audioEngine.processorResponseCalibrationIdentityProvider && !measurements::responseCalibrationMatches(
                path->responseCalibrationIdentity,audioEngine.processorResponseCalibrationIdentityProvider()))
        || (audioEngine.isProcessorIntegrated()
            && path->capturedTopologyIdentifier != audioEngine.getProcessorOutputTopologyIdentifier()))
        return true;
    return std::find (unresolvedTimingOutputs.begin(), unresolvedTimingOutputs.end(), output)
        != unresolvedTimingOutputs.end();
}

void OmnidirectionalMeasurementComponent::reconcileMeasurementTargets()
{
    const auto eligible = eligibleMeasurementOutputs();
    if (! measurementTargetsInitialised)
    {
        selectedMeasurementOutputs = eligible;
        measurementTargetsInitialised = ! eligible.empty();
    }
    else
        selectedMeasurementOutputs.erase (
            std::remove_if (selectedMeasurementOutputs.begin(), selectedMeasurementOutputs.end(),
                [&] (int output) { return std::find (eligible.begin(), eligible.end(), output) == eligible.end(); }),
            selectedMeasurementOutputs.end());
    updateMeasurementTargetButton();
}

void OmnidirectionalMeasurementComponent::selectMeasurementTargets (int mode)
{
    if (isMeasurementOutputSelectionLocked()) return;
    selectedMeasurementOutputs.clear();
    for (const auto output : eligibleMeasurementOutputs())
        if (mode == 1 || (mode == 3 && outputNeedsMeasurement (output)))
            selectedMeasurementOutputs.push_back (output);
    measurementTargetsInitialised = true;
    updateMeasurementTargetButton();
}

void OmnidirectionalMeasurementComponent::updateMeasurementTargetButton()
{
    rebuildMeasurementOutputTiles();
    measurementOutputsHint.setText (measurementOutputTiles.empty()
        ? juce::String::fromUTF8 ("재생 구성 → 출력 채널 배정에서 측정할 스피커·SUB를 지정하세요.")
        : juce::String::fromUTF8 ("여러 개를 선택할 수 있습니다. 이름 없는 출력은 재생 구성 → 출력 채널 배정에서 지정하세요."), juce::dontSendNotification);
    if (audioEngine.isProcessorIntegrated())
        targetOutputLabel.setText (juce::String ((int) selectedMeasurementOutputs.size()) + juce::String::fromUTF8 ("개 출력 선택됨"), juce::dontSendNotification);
    measurementTargetsButton.setButtonText (juce::String::fromUTF8 ("측정 작업..."));
    measurementTargetsButton.setTooltip (
        juce::String::fromUTF8 ("측정할 출력 타일에서 스피커/SUB 출력을 선택하세요. ") +
        juce::String::fromUTF8 ("선택하지 않은 출력의 응답은 유지됩니다. 시간 기준 마커는 계속 재생됩니다."));
    if (onMeasurementOutputSelectionChanged) onMeasurementOutputSelectionChanged();
    updateActionButtons();
}

void OmnidirectionalMeasurementComponent::showMeasurementTargetMenu()
{
    if (isMeasurementOutputSelectionLocked())
        return;
    reconcileMeasurementTargets();
    juce::PopupMenu menu;
    menu.addItem (1, juce::String::fromUTF8 ("스피커 + LFE 모두 선택"));
    menu.addItem (2, juce::String::fromUTF8 ("선택 해제"));
    menu.addItem (3, juce::String::fromUTF8 ("측정이 필요한 출력 선택"));
    menu.addSeparator();
    menu.addItem (4, juce::String::fromUTF8 ("마이크 위치 변경 - 모든 출력 다시 측정"));
    menu.addSeparator();
    menu.addItem (5, selectedMeasurementOutputs.size() > 1
                      ? juce::String::fromUTF8 ("검증: ") + verificationInputBox.getText() : juce::String::fromUTF8 ("선택한 보정 출력 검증"),
                  audioEngine.isProcessorIntegrated() && roomCorrectionWorkspace->appliedSnapshot().has_value()
                      && ! selectedMeasurementOutputs.empty());
    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> safeThis (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&measurementTargetsButton),
        [safeThis] (int result)
        {
            if (safeThis == nullptr || result == 0 || safeThis->isMeasurementOutputSelectionLocked())
                return;
            if (result >= 1 && result <= 3)
                safeThis->selectMeasurementTargets (result);
            else if (result == 4)
            {
                safeThis->roomCorrectionWorkspace->beginNewMeasurementPosition();
                safeThis->selectMeasurementTargets (1);
                safeThis->summaryLabel.setText (
                    juce::String::fromUTF8 ("마이크 위치가 바뀌었습니다. 기존 측정은 참고용으로 유지됩니다. ") +
                    juce::String::fromUTF8 ("전체 보정을 적용하기 전에 모든 스피커/LFE 출력을 측정하세요."), juce::dontSendNotification);
            }
            else if (result == 5)
                safeThis->beginCapture (true);
        });
}

// Outputs can keep their number and roles while the device, the assignment, the
// speaker correction or the microphone position changed. Recheck what is stored.
void OmnidirectionalMeasurementComponent::refreshStoredResultState()
{
    auto changed = displayedMeasurementPositionId != roomCorrectionWorkspace->measurementPositionId();
    displayedMeasurementPositionId = roomCorrectionWorkspace->measurementPositionId();
    for (auto& capture : captures)
    {
        const auto stale = captureTopologyIsStale (capture);
        changed = changed || stale != capture.topologyStale;
        capture.topologyStale = stale;
    }
    if (! changed) return;
    refreshOutputDisplayLabels();
    updateMeasurementTargetButton();
    updateSummary();
}

void OmnidirectionalMeasurementComponent::rebuildCapturesFromWorkspace()
{
    const auto selectedOutput = selectedRecord() != nullptr ? selectedRecord()->routingOutputIndex : -1;
    const auto replacement = roomCorrectionWorkspace->replacementGeneration();
    if (observedWorkspaceReplacementGeneration != replacement)
    {
        observedWorkspaceReplacementGeneration = replacement;
        unresolvedTimingOutputs.clear();
        timingFailures.clear();
        verificationStatus.clear();
        lastInputAnalysisFailure.clear();
        workflowProblem.clear();
        captures.clear(); // Revision numbers of another project can repeat.
    }
    std::vector<CaptureRecord> next;
    for (const auto& path : resultSet().pathsInDisplayOrder())
    {
        if (path.key.target.domain != measurements::MeasurementTargetDomain::hardwareOutput
            || path.key.receiver != measurements::MeasurementReceiverRole::omnidirectionalMicrophone)
            continue;
        const auto existing = std::find_if (captures.begin(), captures.end(), [&] (const auto& capture)
            { return capture.routingOutputIndex == path.key.target.logicalIndex; });
        CaptureRecord capture;
        if (existing != captures.end() && existing->sourceAnalysisRevision == path.analysisRevision
            && existing->capturedUtc == path.capturedUtc)
            capture = std::move (*existing);
        else
        {
            capture.pass.available = ! path.impulseSamples.empty();
            capture.pass.sampleRate = path.sampleRate;
            capture.pass.sweepRangeHz = path.sweepRangeHz;
            capture.pass.finalResponses[0] = path.impulseSamples;
            capture.pass.directPeakSample = path.validatedDirectPeakSample;
            capture.pass.cropStartSample = 0;
        }
        capture.sourceAnalysisRevision = path.analysisRevision;
        capture.playbackOutputChannel = path.playbackOutputChannel;
        capture.routingOutputIndex = path.key.target.logicalIndex;
        capture.measurementInputChannel = path.physicalMicChannel;
        capture.outputRole = path.outputRole;
        capture.capturedOutputChannelCount = path.capturedOutputChannelCount;
        capture.capturedOutputRoles = path.capturedOutputRoles;
        capture.capturedTopologyIdentifier = path.capturedTopologyIdentifier;
        capture.responseCalibrationIdentity = path.responseCalibrationIdentity;
        capture.measurementPositionId = path.measurementPositionId;
        capture.capturedUtc = path.capturedUtc;
        capture.acousticTiming = path.acousticTiming;
        capture.impulseWindow = path.impulseWindow;
        capture.visible = path.visible;
        capture.selectedForExport = path.selectedForExport;
        capture.topologyStale = captureTopologyIsStale (capture);
        next.push_back (std::move (capture));
    }
    captures = std::move (next);
    rebuildCapturedChannelChoices (selectedOutput);
    updateMeasurementTargetButton();
}

bool OmnidirectionalMeasurementComponent::refreshChannelChoicesInternal (
    bool shouldRequestStandaloneTargetSnapshotLoad)
{
    if (workspaceRefreshPending && isShowing())
        triggerAsyncUpdate();
    refreshOutputRouting();

    const auto selectedOutput = outputBox.getSelectedId();
    const auto selectedTarget = targetOutputBox.getSelectedId();
    const auto selectedTimingReference = timingReferenceOutputBox.getSelectedId();

    std::vector<int> nextAvailablePlaybackChannels;
    std::vector<int> nextActiveInputPhysicalChannels;
    juce::StringArray nextInputChannelDisplayNames;
    auto nextProcessorTargetOutputCount = 0;
    std::vector<OutputRole> nextProcessorTargetRoles;
    microphoneSelector.refresh();
    const auto activeInputs = audioEngine.measurementInputMask();
    const auto nextInputDevice = activeInputs.isZero() ? inputDevice : measurement_ui::measurementInputDevice (audioEngine);
    nextActiveInputPhysicalChannels = activeChannelIndices (activeInputs);
    nextInputChannelDisplayNames = audioEngine.measurementInputNames();

    if (auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice())
    {

        if (! audioEngine.isProcessorIntegrated())
            nextAvailablePlaybackChannels = activeChannelIndices (device->getActiveOutputChannels());
    }

    if (audioEngine.isProcessorIntegrated())
    {
        nextProcessorTargetOutputCount = audioEngine.getProcessorOutputChannelCount();
        for (int output = 0; output < nextProcessorTargetOutputCount; ++output)
        {
            nextAvailablePlaybackChannels.push_back (output);
            nextProcessorTargetRoles.push_back (audioEngine.getProcessorOutputRole (output));
        }
    }
    else
    {
        nextProcessorTargetOutputCount = cachedStandaloneTargetOutputCount;
        nextProcessorTargetRoles = cachedStandaloneTargetRoles;
        if (shouldRequestStandaloneTargetSnapshotLoad)
            requestStandaloneTargetSnapshotLoad();
    }

    if ((int) nextProcessorTargetRoles.size() != nextProcessorTargetOutputCount)
        nextProcessorTargetRoles.assign ((size_t) nextProcessorTargetOutputCount, OutputRole::speaker);

    if (channelChoicesInitialised
        && nextInputDevice == inputDevice
        && nextAvailablePlaybackChannels == availablePlaybackChannels
        && nextActiveInputPhysicalChannels == activeInputPhysicalChannels
        && nextInputChannelDisplayNames == inputChannelDisplayNames
        && nextProcessorTargetOutputCount == processorTargetOutputCount
        && nextProcessorTargetRoles == processorTargetRoles)
    {
        refreshStoredResultState();
        updatePlayedLevel();
        return false;
    }

    availablePlaybackChannels = std::move (nextAvailablePlaybackChannels);
    activeInputPhysicalChannels = std::move (nextActiveInputPhysicalChannels);
    inputChannelDisplayNames = std::move (nextInputChannelDisplayNames);
    processorTargetOutputCount = nextProcessorTargetOutputCount;
    processorTargetRoles = std::move (nextProcessorTargetRoles);
    channelChoicesInitialised = true;
    inputDevice = nextInputDevice;

    outputBox.clear();
    targetOutputBox.clear();
    // Only the user or a new measurement may change the microphone of the stored results.
    measurementInputBox.clear (juce::dontSendNotification);
    timingReferenceOutputBox.clear();

    for (size_t index = 0; index < availablePlaybackChannels.size(); ++index)
    {
        if (audioEngine.isProcessorIntegrated()
            && ! measurements::omnidirectionalPolicyForRole (
                processorTargetRoles[(size_t) availablePlaybackChannels[index]]).includeInBatch)
            continue;
        auto name = channelName (audioEngine.isProcessorIntegrated() ? juce::String::fromUTF8 ("하드웨어 출력") : juce::String::fromUTF8 ("장치 출력"),
                                 availablePlaybackChannels[index]);
        const auto target = availablePlaybackChannels[index];
        if (juce::isPositiveAndBelow (target, (int) processorTargetRoles.size())
            && processorTargetRoles[(size_t) target] != OutputRole::speaker)
            name += " (" + toDisplayString (processorTargetRoles[(size_t) target]) + ")";
        outputBox.addItem (name,
                           (int) index + (audioEngine.isProcessorIntegrated() ? 2 : 1));
    }
    for (int output = 0; output < processorTargetOutputCount; ++output)
        targetOutputBox.addItem (juce::String::fromUTF8 ("SPARC 출력 ") + juce::String (output + 1)
                                 + (processorTargetRoles[(size_t) output] != OutputRole::speaker
                                        ? " (" + toDisplayString (processorTargetRoles[(size_t) output]) + ")"
                                        : juce::String()),
                                 output + 1);
    timingReferenceOutputBox.setTextWhenNothingSelected (juce::String::fromUTF8 ("기준 스피커 선택"));
    timingReferenceOutputBox.setTextWhenNoChoicesAvailable (juce::String::fromUTF8 ("사용할 기준 스피커 없음"));
    timingReferenceOutputBox.setTooltip (juce::String::fromUTF8 ("무지향 측정에 필요합니다. 기본 FL 위치는 하드웨어 출력 1입니다."));
    for (size_t index = 0; index < activeInputPhysicalChannels.size(); ++index)
    {
        const auto physical = activeInputPhysicalChannels[index];
        auto text = channelName (juce::String::fromUTF8 ("물리 입력"), physical);
        if (juce::isPositiveAndBelow (physical, inputChannelDisplayNames.size()) && inputChannelDisplayNames[physical].isNotEmpty())
            text += juce::String::fromUTF8 (" · ") + inputChannelDisplayNames[physical];
        measurementInputBox.addItem (text, (int) index + 1);
    }
    for (int output = 0; output < processorTargetOutputCount; ++output)
        if (measurements::omnidirectionalPolicyForRole (
                processorTargetRoles[(size_t) output]).allowTimingReference)
            timingReferenceOutputBox.addItem (juce::String::fromUTF8 ("하드웨어 출력 ") + juce::String (output + 1), output + 2);
    outputBox.setSelectedId (outputBox.indexOfItemId (selectedOutput) >= 0 ? selectedOutput : outputBox.getItemId (0));
    targetOutputBox.setSelectedId (targetOutputBox.indexOfItemId (selectedTarget) >= 0
                                       ? selectedTarget
                                       : (targetOutputBox.indexOfItemId (outputBox.getSelectedId()) >= 0
                                              ? outputBox.getSelectedId() : 1));
    auto input = -1;
    juce::String missing;
    if (! activeInputPhysicalChannels.empty())
    {
        const auto kept = inputMemory.inputsFor (inputDevice, activeInputs, 1);
        input = kept[0];
        missing = measurement_ui::MeasurementInputMemory::missingText (kept, activeInputs);
    }
    setMissingInput (missing);
    const auto microphone = std::find (activeInputPhysicalChannels.begin(), activeInputPhysicalChannels.end(), input);
    measurementInputBox.setSelectedId (microphone != activeInputPhysicalChannels.end()
        ? (int) std::distance (activeInputPhysicalChannels.begin(), microphone) + 1 : 0, juce::dontSendNotification);
    selectedMicrophoneMenuId = measurementInputBox.getSelectedId();
    {
        juce::String deviceName;
        auto physicalChannel = -1;
        if (isShowing() && ! audioEngine.isMeasurementWorkflowBusy())
            audioEngine.setLiveMonitorInputChannels (
                currentMicrophoneInput (deviceName, physicalChannel)
                    ? std::array<int, 2> { physicalChannel, -1 }
                    : std::array<int, 2> { -1, -1 });
    }
    timingReferenceOutputBox.setSelectedId (
        timingReferenceOutputBox.indexOfItemId (selectedTimingReference) >= 0
            ? selectedTimingReference
            : (timingReferenceOutputBox.indexOfItemId (2) >= 0 ? 2 : 0),
        juce::dontSendNotification);
    timingReferenceOutputIndex = juce::jmax (-1, timingReferenceOutputBox.getSelectedId() - 2);
    loadTimingReferenceDistance();
    updateFixedTimingReference();
    if (previousProcessorTargetOutputCount >= 0
        && (previousProcessorTargetOutputCount != processorTargetOutputCount
            || previousProcessorTargetRoles != processorTargetRoles))
    {
        for (auto& capture : captures)
        {
            const auto outputStillMatches =
                juce::isPositiveAndBelow (
                    capture.routingOutputIndex, processorTargetOutputCount)
                && processorTargetRoles[(size_t) capture.routingOutputIndex]
                    == capture.outputRole;
            const auto reference = capture.acousticTiming.referenceOutputIndex;
            const auto referenceStillEligible =
                ! usableTimingForOutput (capture.acousticTiming, capture.outputRole)
                || (juce::isPositiveAndBelow (
                        reference, processorTargetOutputCount)
                    && measurements::omnidirectionalPolicyForRole (
                           processorTargetRoles[(size_t) reference])
                           .allowTimingReference);
            capture.topologyStale =
                captureTopologyIsStale (capture)
                || ! outputStillMatches
                || ! referenceStillEligible
                || capture.capturedOutputChannelCount != processorTargetOutputCount
                || capture.capturedOutputRoles != processorTargetRoles;
        }
    }
    refreshOutputDisplayLabels();
    reconcileMeasurementTargets();
    previousProcessorTargetOutputCount = processorTargetOutputCount;
    previousProcessorTargetRoles = processorTargetRoles;
    unresolvedTimingOutputs.erase (
        std::remove_if (unresolvedTimingOutputs.begin(),
                        unresolvedTimingOutputs.end(),
                        [this] (int output)
                        {
                            return ! juce::isPositiveAndBelow (output, processorTargetOutputCount);
                        }),
        unresolvedTimingOutputs.end());
    updateSummary();
    return true;
}

void OmnidirectionalMeasurementComponent::requestStandaloneTargetSnapshotLoad()
{
    if (audioEngine.isProcessorIntegrated())
        return;

    if (targetSnapshotLoadActive)
    {
        targetSnapshotLoadFollowUp = true;
        return;
    }

    targetSnapshotLoadActive = true;
    const auto generation = ++targetSnapshotLoadGeneration;
    targetSnapshotLoadPool.addJob (
        new TargetSnapshotLoadJob (
            juce::Component::SafePointer<OmnidirectionalMeasurementComponent> (this),
            generation,
            measurements::roomCorrectionTargetSnapshotFile (appStateStore.getSharedFilterDirectory())),
        true);
}

void OmnidirectionalMeasurementComponent::installStandaloneTargetSnapshotLoad (
    int generation,
    bool loaded,
    measurements::RoomCorrectionTargetSnapshot snapshot)
{
    if (generation != targetSnapshotLoadGeneration)
        return;

    targetSnapshotLoadActive = false;
    cachedStandaloneTargetOutputCount = loaded ? snapshot.outputChannelCount : 0;
    cachedStandaloneTargetRoles = loaded ? std::move (snapshot.outputRoles) : std::vector<OutputRole> {};
    if ((int) cachedStandaloneTargetRoles.size() != cachedStandaloneTargetOutputCount)
    {
        cachedStandaloneTargetRoles.assign ((size_t) cachedStandaloneTargetOutputCount, OutputRole::speaker);
        if (loaded)
            for (const auto output : snapshot.trOutputChannels)
                if (juce::isPositiveAndBelow (output, cachedStandaloneTargetOutputCount))
                    cachedStandaloneTargetRoles[(size_t) output] = OutputRole::tr;
    }

    const auto runFollowUp = targetSnapshotLoadFollowUp;
    targetSnapshotLoadFollowUp = false;
    refreshChannelChoicesInternal (false);
    if (runFollowUp)
        requestStandaloneTargetSnapshotLoad();
}

void OmnidirectionalMeasurementComponent::setCaptureConfigurationEnabled (bool enabled)
{
    if (! enabled) invalidateInlineFeatureEditor();
    captureConfigurationEnabled = enabled;
    updateCaptureConfigurationControls();
    if (captureLockChanged != nullptr)
        captureLockChanged (! enabled);
}

void OmnidirectionalMeasurementComponent::setSharedSessionBusy (bool busy)
{
    if (sharedSessionBusy == busy)
        return;

    if (busy) invalidateInlineFeatureEditor();
    sharedSessionBusy = busy;
    updateCaptureConfigurationControls();
    updateSummary();
}

void OmnidirectionalMeasurementComponent::updateCaptureConfigurationControls()
{
    const auto interactionEnabled = captureConfigurationEnabled && ! sharedSessionBusy && ! selectedExportInFlight;
    refreshChannelsButton.setEnabled (interactionEnabled);
    microphoneSelector.setEnabled (interactionEnabled && ! calibrationLoadActive && ! captureAnalysisInFlight && ! targetSnapshotLoadActive);
    outputBox.setEnabled (interactionEnabled);
    measurementTargetsButton.setEnabled (interactionEnabled);
    for (auto& tile : measurementOutputTiles) tile->setEnabled (! isMeasurementOutputSelectionLocked());
    targetOutputBox.setEnabled (interactionEnabled);
    measurementInputBox.setEnabled (interactionEnabled);
    timingReferenceOutputBox.setEnabled (interactionEnabled && ! audioEngine.isProcessorIntegrated());
    timingReferenceDistanceEditor.setEnabled (interactionEnabled && timingReferenceOutputIndex >= 0);
    sweepStartSlider.setEnabled (interactionEnabled);
    sweepEndSlider.setEnabled (interactionEnabled);
    durationSlider.setEnabled (interactionEnabled);
    gainSlider.setEnabled (interactionEnabled);
    channelLevelsButton.setEnabled(interactionEnabled);
    levelBandBox.setEnabled (interactionEnabled);
    verificationInputBox.setEnabled (interactionEnabled && audioEngine.isProcessorIntegrated() && ! isActionActive());
    updateActionButtons();
    if (! interactionEnabled)
    {
        clearCaptureButton.setEnabled (false);
        impulseWindowButton.setEnabled (false);
    }
    updateResultControls();
    updateMicrophoneCalibrationControls();
}

void OmnidirectionalMeasurementComponent::updateActionButtons()
{
    const auto outputSelectionLocked = isMeasurementOutputSelectionLocked();
    measurementTargetsButton.setEnabled (! outputSelectionLocked);
    for (auto& tile : measurementOutputTiles)
        tile->setEnabled (! outputSelectionLocked);
    if (lastOutputSelectionLocked != outputSelectionLocked)
    {
        lastOutputSelectionLocked = outputSelectionLocked;
        if (onMeasurementOutputSelectionLockChanged)
            onMeasurementOutputSelectionLockChanged (outputSelectionLocked);
    }
    const auto actionActive = captureActive || levelCheckActive || selectedExportInFlight;
    const auto otherWorkflowActive = audioEngine.isMeasurementWorkflowBusy()
        && ! audioEngine.isMeasurementWorkflowOwnedBy (this)
        && (! selectedExportLease || ! audioEngine.isMeasurementWorkflowOwnedBy (selectedExportLease.get()));
    const auto idleActionAvailable = ! actionActive
                                  && captureConfigurationEnabled
                                  && ! sharedSessionBusy
                                  && ! calibrationLoadActive
                                  && ! otherWorkflowActive;
    const auto updateButton = [] (juce::TextButton& button,
                                  const juce::String& text,
                                  juce::Colour colour,
                                  bool enabled)
    {
        if (button.getButtonText() != text)
            button.setButtonText (text);
        if (button.findColour (juce::TextButton::buttonColourId) != colour)
            button.setColour (juce::TextButton::buttonColourId, colour);
        if (button.isEnabled() != enabled)
            button.setEnabled (enabled);
    };
    const auto stopColour = juce::Colour (0xffa83c35);
    const auto idleColour = ui::accentColour();
    updateButton (checkLevelsButton, levelCheckActive ? juce::String::fromUTF8("중지") : juce::String::fromUTF8 ("레벨 확인"),
                  levelCheckActive ? stopColour : idleColour,
                  levelCheckActive || idleActionAvailable);
    updateButton (measureButton, captureActive ? juce::String::fromUTF8("측정 중지") : juce::String::fromUTF8("측정 시작"),
                  captureActive ? stopColour : idleColour,
                  captureActive || (idleActionAvailable
                      && (! audioEngine.isProcessorIntegrated() || ! selectedMeasurementOutputs.empty())));
    const auto unavailable = selectedExportInFlight
        ? juce::String (juce::String::fromUTF8 ("고정된 측정 결과를 저장 중입니다. WAV와 JSON 저장이 끝날 때까지 기다리세요."))
        : sharedSessionBusy || otherWorkflowActive
        ? juce::String (juce::String::fromUTF8 ("다른 측정이 오디오를 사용 중입니다. 해당 측정을 완료하거나 취소하세요."))
        : calibrationLoadActive ? juce::String (juce::String::fromUTF8 ("마이크 보정 파일을 불러올 때까지 기다리세요."))
        : ! captureConfigurationEnabled && ! actionActive
            ? juce::String (juce::String::fromUTF8 ("현재 작업이 측정 설정을 잠갔습니다. 먼저 해당 작업을 완료하세요."))
        : juce::String();
    updatePlayedLevel();
    checkLevelsButton.setTooltip (levelCheckActive ? juce::String::fromUTF8 ("레벨 확인을 중지합니다. 기존 측정 결과는 유지됩니다.")
        : unavailable.isNotEmpty() ? unavailable
        : captureActive ? juce::String::fromUTF8 ("측정이나 분석 완료를 기다리거나 중지를 누르세요.")
        : juce::String::fromUTF8 ("선택한 레벨 확인 출력을 재생하고 측정 전에 마이크 게인을 조절하세요."));
    measureButton.setTooltip (captureActive ? juce::String::fromUTF8 ("현재 측정을 중지합니다. 이전 완료 응답은 유지됩니다.")
        : unavailable.isNotEmpty() ? unavailable
        : levelCheckActive ? juce::String::fromUTF8 ("측정 전에 레벨 확인을 중지하세요.")
        : audioEngine.isProcessorIntegrated() && selectedMeasurementOutputs.empty()
            ? juce::String::fromUTF8 ("위에서 스피커 또는 LFE 출력을 하나 이상 선택하세요. 선택하지 않은 저장 응답은 유지됩니다.")
        : juce::String::fromUTF8 ("선택한 스피커 / SUB 원본 경로를 측정합니다. 보정 설계 전에 시간과 응답 품질을 확인하세요."));
    clearCaptureButton.setTooltip (juce::String::fromUTF8 ("선택한 저장 응답을 지웁니다. 다른 출력은 유지됩니다."));
    updateWorkflowHeader();
}

void OmnidirectionalMeasurementComponent::updateWorkflowHeader()
{
    using measurement_ui::WorkflowStep;
    const auto width = juce::jmax (100, getWidth() - 8);
    const auto previousHeight = workflowHeader.preferredHeight (width);
    const auto otherWorkflowActive = sharedSessionBusy
        || (audioEngine.isMeasurementWorkflowBusy() && ! audioEngine.isMeasurementWorkflowOwnedBy (this)
            && (! selectedExportLease || ! audioEngine.isMeasurementWorkflowOwnedBy (selectedExportLease.get())));
    juce::String outputs;
    if (audioEngine.isProcessorIntegrated())
    {
        for (size_t i = 0; i < selectedMeasurementOutputs.size() && i < 8; ++i)
            outputs += (i == 0 ? "" : ", ") + juce::String (selectedMeasurementOutputs[i] + 1);
        if (selectedMeasurementOutputs.size() > 8) outputs += ", ...";
    }
    else
        outputs = outputBox.getText();
    auto context = juce::String::fromUTF8 ("출력: ") + (outputs.isEmpty() ? juce::String (juce::String::fromUTF8 ("선택 없음")) : outputs)
        + juce::String::fromUTF8 (" | 마이크: ") + (measurementInputBox.getText().isNotEmpty()
            ? measurementInputBox.getText() : juce::String (juce::String::fromUTF8 ("입력 선택")))
        + juce::String::fromUTF8 (" | 시간 기준: ") + (timingReferenceOutputIndex >= 0
            ? juce::String::fromUTF8 ("출력 ") + juce::String (timingReferenceOutputIndex + 1) : juce::String (juce::String::fromUTF8 ("사용 불가")));
    if (verificationStatus.isNotEmpty()) context += juce::String::fromUTF8 (" | 검증: 결과 안내 참조");
    auto step = WorkflowStep::setup;
    juce::String next;
    const auto inputIdentity = currentMicrophoneIdentity();
    const auto& storedIdentity = roomCorrectionWorkspace->measurementInputIdentity();
    if (selectedExportInFlight)
    {
        step = WorkflowStep::save;
        next = juce::String::fromUTF8 ("WAV와 해당 JSON 저장이 끝날 때까지 기다리세요. 파일 내보내기는 보정을 적용하지 않습니다.");
    }
    else if (captureAnalysisInFlight)
    {
        step = WorkflowStep::analysis;
        next = juce::String::fromUTF8 ("응답과 시간 분석 완료를 기다리거나 중지하세요. 이전 완료 응답은 유지됩니다.");
    }
    else if (captureActive)
    {
        step = WorkflowStep::capture;
        next = juce::String::fromUTF8 ("스윕이 끝날 때까지 마이크와 청취 환경을 유지하세요.");
    }
    else if (levelCheckActive)
    {
        step = WorkflowStep::levelCheck;
        next = juce::String::fromUTF8 ("레벨을 조절한 뒤 레벨 확인을 중지하고 측정하세요.");
    }
    else if (otherWorkflowActive)
        next = juce::String::fromUTF8 ("다른 페이지의 측정을 완료하거나 취소한 뒤 돌아오세요.");
    else if (calibrationLoadActive)
        next = juce::String::fromUTF8 ("마이크 보정 파일을 불러올 때까지 기다리세요.");
    else if (! captureConfigurationEnabled)
        next = juce::String::fromUTF8 ("현재 작업을 완료하면 측정 설정 잠금이 풀립니다.");
    else if (missingInput.isNotEmpty())
        next = missingInput;
    else if (workflowProblem.isNotEmpty())
    {
        step = WorkflowStep::review;
        next = workflowProblem + juce::String::fromUTF8 (" 이전 완료 응답은 유지됩니다.");
    }
    else if (! captures.empty() && inputIdentity.isNotEmpty() && storedIdentity.isNotEmpty() && inputIdentity != storedIdentity)
        next = juce::String::fromUTF8 ("마이크 입력이 저장된 측정과 다릅니다. 이 입력으로 측정하면 모든 스피커/LFE 출력을 다시 측정해야 합니다.");
    else if (! unresolvedTimingOutputs.empty())
    {
        step = WorkflowStep::review;
        next = juce::String::fromUTF8 ("시간 관련 안내를 확인하고 문제가 남은 출력을 다시 측정하세요. 이전 유효 응답은 유지됩니다.");
    }
    else if (! captures.empty() || verificationStatus.isNotEmpty())
    {
        step = WorkflowStep::review;
        next = juce::String::fromUTF8 ("아래에서 시간과 응답을 확인하세요. 룸 보정 > 보정에서 계속할 수 있습니다. 파일 내보내기는 필터를 적용하지 않습니다.");
    }
    else if (audioEngine.isProcessorIntegrated() && selectedMeasurementOutputs.empty())
        next = juce::String::fromUTF8 ("측정할 스피커 / SUB 출력을 선택하세요. 선택하지 않은 저장 응답은 유지됩니다.");
    else if (measurementInputBox.getSelectedId() <= 0 || activeInputPhysicalChannels.empty())
        next = juce::String::fromUTF8 ("활성 마이크 입력을 선택한 뒤 레벨을 확인하세요.");
    else if (timingReferenceOutputIndex < 0)
        next = juce::String::fromUTF8 ("측정 전에 유효한 시간 기준 스피커를 선택하세요.");
    else
        next = juce::String::fromUTF8 ("레벨을 확인한 뒤 측정하세요. 보정 설계 전에 원본 응답을 확인할 수 있습니다.");
    workflowHeader.setSummary (verificationCapture ? juce::String::fromUTF8 ("보정 출력 검증") : juce::String::fromUTF8 ("공간 / 스피커 측정"),
                               step, context, next);
    captureActionStatus.setText(workflowHeader.captureStateText(),juce::dontSendNotification);
    if (isShowing()) resultHandoff.setState (readResultHandoff());
    if (getWidth() > 0 && previousHeight != workflowHeader.preferredHeight (width))
    {
        resized();
        if (onPreferredHeightChanged) onPreferredHeightChanged();
    }
}

void OmnidirectionalMeasurementComponent::resetCaptureSequenceState()
{
    audioEngine.endMeasurementPostProcessing (this);
    captureAnalysisInFlight = false;
    captureActive = false;
    levelCheckActive = false;
    pendingMeasurementInputChannel = -1;
    pendingTimingReferenceOutputIndex = -1;
    pendingTimingReferencePlaybackChannel = -1;
    pendingBatchTargets.clear();
    activeTimingSequence = {};
    verificationCapture = false;
    pendingVerificationOutputs.clear();
    pendingVerificationChannelGains.clear();
    releaseMeasurementWorkflow();
    setCaptureConfigurationEnabled (true);
    updateSummary();
}

bool OmnidirectionalMeasurementComponent::acquireMeasurementWorkflow()
{
    if (measurementWorkflowLeaseHeld)
        return true;
    if (! audioEngine.beginMeasurementWorkflow (this))
        return false;
    measurementWorkflowLeaseHeld = true;
    return true;
}

void OmnidirectionalMeasurementComponent::releaseMeasurementWorkflow() noexcept
{
    if (! measurementWorkflowLeaseHeld)
        return;
    if (audioEngine.endMeasurementWorkflow (this))
        measurementWorkflowLeaseHeld = false;
}

bool OmnidirectionalMeasurementComponent::checkOutputRouting()
{
    if (! audioEngine.isProcessorIntegrated()) return true;
    if (outputRoutingReady && outputRoutingReady())
    {
        refreshOutputRouting();
        if (processorTargetOutputCount == audioEngine.getProcessorOutputChannelCount()
            && (! outputRoutingProvider || outputPreviewRoles == processorTargetRoles))
            return true;
    }
    showRefusal (juce::String::fromUTF8 ("재생 구성에서 현재 장치의 출력 포트와 채널 배정을 확인한 뒤 측정하세요."));
    return false;
}

void OmnidirectionalMeasurementComponent::beginLevelCheck()
{
    workflowProblem.clear();
    if (! checkOutputRouting()) return;
    if (calibrationLoadActive)
    {
        showRefusal (juce::String::fromUTF8 ("마이크 주파수 응답 보정 파일을 불러올 때까지 기다리세요."));
        return;
    }
    if (sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy())
    {
        showRefusal (juce::String::fromUTF8 ("다른 측정 작업이 진행 중입니다."));
        return;
    }

    const auto measurementIndex = measurementInputBox.getSelectedId() - 1;
    if (! juce::isPositiveAndBelow (measurementIndex, (int) activeInputPhysicalChannels.size()))
    {
        showRefusal (missingInput.isNotEmpty() ? missingInput : juce::String::fromUTF8 ("활성 측정 마이크 입력 하나를 선택하세요."));
        return;
    }

    if (audioEngine.isProcessorIntegrated() && outputBox.getSelectedId() == 1)
    {
        showRefusal (juce::String::fromUTF8 ("레벨 확인에 사용할 하드웨어 출력 하나를 선택하세요."));
        return;
    }

    const auto outputIndex = outputBox.getSelectedId() - (audioEngine.isProcessorIntegrated() ? 2 : 1);
    if (! juce::isPositiveAndBelow (outputIndex, (int) availablePlaybackChannels.size()))
    {
        showRefusal (juce::String::fromUTF8 ("레벨 확인에 사용할 수 있는 출력 하나를 선택하세요."));
        return;
    }

    auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice();
    if (device == nullptr || device->getCurrentSampleRate() <= 0.0)
    {
        showRefusal (juce::String::fromUTF8 ("활성 측정 오디오 장치가 없습니다."));
        return;
    }

    auto band = BrirMeasurementProcessor::LevelCheckBand::speaker;
    if (levelBandBox.getSelectedId() == 2)
        band = BrirMeasurementProcessor::LevelCheckBand::lowFrequency;
    else if (levelBandBox.getSelectedId() == 3)
        band = BrirMeasurementProcessor::LevelCheckBand::fullRange;

    std::array<std::vector<float>, 2> signals {
        BrirMeasurementProcessor::createBandPassedPinkNoise (device->getCurrentSampleRate(), 1.0, band, 0x51A3),
        {}
    };
    MeasurementLevelCheckTarget target;
    target.route = audioEngine.isProcessorIntegrated() ? MeasurementSignalRoute::processorOutput
                                                       : MeasurementSignalRoute::deviceOutput;
    target.outputChannels = { availablePlaybackChannels[(size_t) outputIndex], -1 };
    target.outputChannelCount = 1;

    juce::String error;
    if (! acquireMeasurementWorkflow())
    {
        showRefusal (juce::String::fromUTF8 ("다른 측정이 이미 진행 중입니다."));
        return;
    }
    if (! audioEngine.startMeasurementLevelCheck (signals,
                                                   target,
                                                   (float) dbToGain (gainSlider.getValue()),
                                                   error,
                                                   { activeInputPhysicalChannels[(size_t) measurementIndex], -1 },
                                                   this))
    {
        releaseMeasurementWorkflow();
        showRefusal (juce::String::fromUTF8 ("레벨 확인 시작 실패: ") + error);
        return;
    }

    levelCheckActive = true;
    setCaptureConfigurationEnabled (false);
    summaryLabel.setText (juce::String::fromUTF8 ("레벨 확인 중인 하드웨어 출력: ")
                              + juce::String (target.outputChannels[0] + 1) + ".",
                          juce::dontSendNotification);
}

juce::String OmnidirectionalMeasurementComponent::verificationExcitationDescription() const
{
    juce::String note;
    note += pendingVerificationOutputs.size() > 1
        ? juce::String::fromUTF8 (" XTC 뒤 입력 ") + (pendingVerificationInputIndex == 0 ? "L" : "R") + juce::String::fromUTF8 ("에 신호를 넣었습니다. 선택한 출력의 게인:")
        : juce::String::fromUTF8 (" 단일 출력의 신호 게인은 1입니다. 선택한 출력의 게인:");
    for (size_t index = 0; index < pendingVerificationOutputs.size(); ++index)
        note += " " + juce::String (pendingVerificationOutputs[index] + 1) + "="
            + (index < pendingVerificationChannelGains.size() ? juce::String (pendingVerificationChannelGains[index], 1) : juce::String::fromUTF8 ("알 수 없음"));
    note += juce::String::fromUTF8 (". 재생 게인 ") + juce::String (pendingVerificationPlaybackGainDb, 1)
        + juce::String::fromUTF8 (" dB. 원래 측정과 재생·마이크 게인이 같을 때만 레벨을 비교하세요.");
    return note;
}

bool OmnidirectionalMeasurementComponent::prepareVerificationExcitation (juce::String& error)
{
    error.clear();
    pendingVerificationOutputs.clear();
    pendingVerificationChannelGains.clear();
    pendingVerificationInputIndex = verificationInputBox.getSelectedId() - 1;
    pendingVerificationPlaybackGainDb = gainSlider.getValue();
    if (pendingBatchTargets.empty() || pendingVerificationInputIndex < 0 || pendingVerificationInputIndex > 1)
    {
        error = juce::String::fromUTF8 ("검증 입력과 스피커/LFE 출력을 하나 이상 선택하세요.");
        return false;
    }
    const bool single = pendingBatchTargets.size() == 1;
    for (const auto& target : pendingBatchTargets)
    {
        pendingVerificationOutputs.push_back (target.routingOutputIndex);
        const auto source = audioEngine.getProcessorOutputSource (target.routingOutputIndex);
        pendingVerificationChannelGains.push_back (single || outputSourceIncludesProgramBus (source, pendingVerificationInputIndex) ? 1.0f : 0.0f);
    }
    if (std::none_of (pendingVerificationChannelGains.begin(), pendingVerificationChannelGains.end(), [] (float gain) { return gain > 0.0f; }))
    {
        error = juce::String::fromUTF8 ("선택한 출력 중 다음 유닛에 연결된 출력이 없습니다: ") + juce::String (pendingVerificationInputIndex == 0 ? "L" : "R")
            + juce::String::fromUTF8 (". 해당 스피커/LFE 출력을 선택하거나 검증 입력을 바꾸세요.");
        return false;
    }
    return true;
}

void OmnidirectionalMeasurementComponent::beginCapture (bool verification)
{
    workflowProblem.clear();
    if (! checkOutputRouting()) return;
    if (roomCorrectionWorkspace == nullptr)
    {
        showRefusal (juce::String::fromUTF8 ("룸 보정 작업 공간을 사용할 수 없습니다."));
        return;
    }
    rebuildCapturesFromWorkspace();
    if (verification && (! audioEngine.isProcessorIntegrated()
        || ! roomCorrectionWorkspace->appliedSnapshot().has_value()
        || audioEngine.getProcessorAppliedRevision() == 0))
    {
        showRefusal (juce::String::fromUTF8 ("보정 출력 검증 전에 전체 시스템 보정을 적용하세요."));
        return;
    }
    if (calibrationLoadActive)
    {
        showRefusal (juce::String::fromUTF8 ("마이크 주파수 응답 보정 파일을 불러올 때까지 기다리세요."));
        return;
    }
    if (sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy())
    {
        updateSummary();
        return;
    }
    const auto measurementIndex = measurementInputBox.getSelectedId() - 1;
    if (! juce::isPositiveAndBelow (measurementIndex, (int) activeInputPhysicalChannels.size()))
    {
        showRefusal (missingInput.isNotEmpty() ? missingInput : juce::String::fromUTF8 ("활성 측정 마이크 입력 하나를 선택하세요."));
        return;
    }
    const auto measurementInputChannel = activeInputPhysicalChannels[(size_t) measurementIndex];
    auto* device = const_cast<juce::AudioIODevice*> (audioEngine.getDeviceManager().getCurrentAudioDevice());
    if (device == nullptr || device->getCurrentSampleRate() <= 0.0)
    {
        showRefusal (juce::String::fromUTF8 ("활성 측정 오디오 장치가 없습니다."));
        return;
    }

    const auto inputIdentity = currentMicrophoneIdentity();
    if (! updateMeasurementInputIdentity (inputIdentity, verification))
    {
        if (inputIdentity.isEmpty())
            showRefusal (juce::String::fromUTF8 ("측정 전에 사용할 수 있는 마이크 입력 장치를 선택하세요."));
        return;
    }
    updateFixedTimingReference();
    const auto selectedTimingReference = timingReferenceOutputIndex;
    if (! juce::isPositiveAndBelow (selectedTimingReference, processorTargetOutputCount)
        || ! measurements::omnidirectionalPolicyForRole (
                 processorTargetRoles[(size_t) selectedTimingReference]).allowTimingReference)
    {
        showRefusal (audioEngine.isProcessorIntegrated()
                                  ? juce::String::fromUTF8 ("재생 구성 → 출력 채널 배정에서 FL을 지정한 뒤 측정하세요.")
                                  : juce::String::fromUTF8 ("음향 시간 기준으로 사용할 스피커 출력을 선택하세요."));
        return;
    }

    const auto explicitlySelectedOutput = audioEngine.isProcessorIntegrated()
        ? -1 : targetOutputBox.getSelectedId() - 1;

    const auto explicitRole = juce::isPositiveAndBelow (
        explicitlySelectedOutput, (int) processorTargetRoles.size())
        ? processorTargetRoles[(size_t) explicitlySelectedOutput]
        : OutputRole::speaker;
    const auto& explicitPolicy = measurements::omnidirectionalPolicyForRole (explicitRole);
    if (explicitlySelectedOutput >= 0 && ! explicitPolicy.allowExplicitMeasurement)
    {
        showRefusal (juce::String::fromUTF8 ("선택한 출력 역할은 직접 측정할 수 없습니다."));
        return;
    }
    if (explicitlySelectedOutput >= 0
        && explicitPolicy.requireExplicitConfirmation
        && confirmedRestrictedOutputIndex != explicitlySelectedOutput)
    {
        const auto outputToConfirm = explicitlySelectedOutput;
        const auto roleToConfirm = explicitRole;
        juce::Component::SafePointer<OmnidirectionalMeasurementComponent> safeThis (this);
        juce::AlertWindow::showAsync (
            juce::MessageBoxOptions()
                .withIconType (juce::MessageBoxIconType::WarningIcon)
                .withTitle (juce::String::fromUTF8 ("측정: ") + toDisplayString (roleToConfirm) + juce::String::fromUTF8 (" 출력?"))
                .withMessage (juce::String::fromUTF8 ("하드웨어 출력 ") + juce::String (outputToConfirm + 1)
                              + juce::String::fromUTF8 ("의 지정된 역할: ") + toDisplayString (roleToConfirm)
                              + juce::String::fromUTF8 (". 해당 출력에 맞는 측정 설정인 경우에만 계속하세요."))
                .withButton (juce::String::fromUTF8("측정"))
                .withButton (juce::String::fromUTF8("취소"))
                .withAssociatedComponent (this),
            [safeThis, outputToConfirm] (int result)
            {
                if (safeThis != nullptr && result == 1)
                {
                    safeThis->confirmedRestrictedOutputIndex = outputToConfirm;
                    safeThis->beginCapture();
                }
            });
        return;
    }
    confirmedRestrictedOutputIndex = -1;

    const auto sampleRate = device->getCurrentSampleRate();
    activeProcessingOptions = measurements::makeOmnidirectionalProcessingOptions (
        sampleRate, sweepStartSlider.getValue());
    const auto resolvedSweep = resolveCurrentSweep (sampleRate);
    if (! resolvedSweep.valid || activeProcessingOptions.outputLength <= 0)
    {
        showRefusal (resolvedSweep.error.isNotEmpty()
                                  ? resolvedSweep.error
                                  : juce::String (juce::String::fromUTF8 ("무지향 응답 보관 설정이 유효하지 않습니다.")));
        return;
    }
    saveMeasurementPreferences();
    commitTimingReferenceDistance();
    auto sweepDefinition = resolvedSweep.definition;
    const auto extraTailSeconds = verification
        ? juce::jmax (0.0, audioEngine.getProcessorMaximumOutputDelayMs()) / 1000.0 + 4096.0 / sampleRate
        : 0.0;
    if (! std::isfinite (extraTailSeconds) || extraTailSeconds > 10.0)
    {
        showRefusal (juce::String::fromUTF8 ("적용된 출력 지연이 검증 녹음 범위를 벗어납니다."));
        return;
    }
    sweepDefinition.tailSamples += (int) std::ceil (extraTailSeconds * sampleRate);
    activeSweep = BrirMeasurementProcessor::prepareSweep (sweepDefinition);
    if (activeSweep.playbackSignal.empty())
    {
        showRefusal (juce::String::fromUTF8 ("스윕 준비에 실패했습니다."));
        return;
    }

    pendingBatchTargets.clear();
    if (audioEngine.isProcessorIntegrated())
    {
        for (const auto output : selectedMeasurementOutputs)
        {
            if (! juce::isPositiveAndBelow (output, processorTargetOutputCount)
                || ! measurements::omnidirectionalPolicyForRole (
                     processorTargetRoles[(size_t) output]).includeInBatch)
                continue;
            pendingBatchTargets.push_back ({
                output,
                output,
                processorTargetRoles[(size_t) output],
                processorTargetOutputCount,
                processorTargetRoles,
                {}
            });
        }
    }
    else
    {
        const auto outputIndex = outputBox.getSelectedId() - (audioEngine.isProcessorIntegrated() ? 2 : 1);
        if (! juce::isPositiveAndBelow (outputIndex, (int) availablePlaybackChannels.size()))
        {
            showRefusal (juce::String::fromUTF8 ("측정할 하드웨어 출력을 선택하세요."));
            return;
        }
        const auto targetOutputIndex = audioEngine.isProcessorIntegrated()
            ? availablePlaybackChannels[(size_t) outputIndex]
            : targetOutputBox.getSelectedId() - 1;
        if (! juce::isPositiveAndBelow (targetOutputIndex, processorTargetOutputCount))
        {
            showRefusal (juce::String::fromUTF8 ("선택한 SPARC 출력 대상을 사용할 수 없습니다."));
            return;
        }
        pendingBatchTargets.push_back ({
            availablePlaybackChannels[(size_t) outputIndex],
            targetOutputIndex,
            processorTargetRoles[(size_t) targetOutputIndex],
            processorTargetOutputCount,
            processorTargetRoles,
            {}
        });
    }
    if (pendingBatchTargets.empty())
    {
        showRefusal (juce::String::fromUTF8 ("측정할 스피커 또는 LFE 출력을 하나 이상 선택하세요."));
        return;
    }

    for (auto& target : pendingBatchTargets)
        target.allowReferenceAlignedTarget = target.outputRole == OutputRole::lfe
            && (! verification || pendingBatchTargets.size() == 1);

    auto referencePlaybackChannel = selectedTimingReference;
    if (! audioEngine.isProcessorIntegrated())
    {
        // Standalone capture only knows the selected target-to-device mapping. A
        // different reference can be mapped by identity only when the selected
        // target also has that identity; otherwise the device routing is ambiguous.
        const auto targetOutput = pendingBatchTargets.front().routingOutputIndex;
        const auto targetPlayback = pendingBatchTargets.front().playbackOutputChannel;
        if (selectedTimingReference == targetOutput)
            referencePlaybackChannel = targetPlayback;
        else if (targetOutput == targetPlayback
                 && std::find (availablePlaybackChannels.begin(), availablePlaybackChannels.end(),
                               selectedTimingReference) != availablePlaybackChannels.end())
            referencePlaybackChannel = selectedTimingReference;
        else
        {
            showRefusal (juce::String::fromUTF8 ("독립 측정의 음향 시간 기준에는 대상과 기준 출력의 명확한 논리 채널 / 장치 채널 연결이 필요합니다."));
            return;
        }
    }

    activeTimingSettings = {};
    activeTimingSettings.maximumRouteSeconds += extraTailSeconds;
    activeTimingSequence = measurements::prepareAcousticTimingSequence (
        device->getCurrentSampleRate(), activeSweep, activeTimingSettings);
    if (! activeTimingSequence.valid)
    {
        showRefusal (juce::String::fromUTF8 ("음향 시간 측정 준비 실패: ") + activeTimingSequence.error);
        return;
    }

    if (verification)
    {
        juce::String verificationError;
        if (! prepareVerificationExcitation (verificationError))
        {
            showRefusal (verificationError);
            return;
        }
    }

    if (! acquireMeasurementWorkflow())
    {
        showRefusal (juce::String::fromUTF8 ("다른 측정이 이미 진행 중입니다."));
        return;
    }

    ++captureGeneration;
    verificationCapture = verification;
    pendingVerificationLimited = false;
    if (verification)
    {
        // The first selected output may be silent for the requested input.
        // Analyse against an actually excited target, preferring a main speaker.
        size_t representative = 0;
        for (size_t index = 0; index < pendingBatchTargets.size(); ++index)
            if (pendingVerificationChannelGains[index] > 0.0f)
            {
                representative = index;
                if (pendingBatchTargets[index].outputRole == OutputRole::speaker) break;
            }
        const auto target = pendingBatchTargets[representative];
        pendingBatchTargets = { target }; // One recorded acoustic sum, all selected gains remain in the plan.
    }
    else
    {
        pendingVerificationOutputs.clear();
        pendingVerificationChannelGains.clear();
    }
    pendingAppliedRevision = audioEngine.getProcessorAppliedRevision();
    pendingAppliedWorkspaceRevision = roomCorrectionWorkspace->appliedRevision();
    pendingDeviceLifecycleGeneration = audioEngine.getAudioDeviceLifecycleGeneration();
    pendingTopologyIdentifier = audioEngine.getProcessorOutputTopologyIdentifier();
    pendingMeasurementPositionId = roomCorrectionWorkspace->measurementPositionId();
    pendingMeasurementInputIdentity = inputIdentity;
    pendingMeasurementInputChannel = measurementInputChannel;
    pendingTimingReferenceOutputIndex = selectedTimingReference;
    pendingTimingReferencePlaybackChannel = referencePlaybackChannel;
    timingFailures.clear();
    workflowProblem.clear();
    captureActive = true;
    setCaptureConfigurationEnabled (false);
    startBatchCapture();
}

void OmnidirectionalMeasurementComponent::startBatchCapture()
{
    if (pendingBatchTargets.empty())
    {
        resetCaptureSequenceState();
        showRefusal (juce::String::fromUTF8 ("사용할 측정 대상이 없습니다."));
        return;
    }

    auto* device = const_cast<juce::AudioIODevice*> (audioEngine.getDeviceManager().getCurrentAudioDevice());
    if (device == nullptr || pendingMeasurementInputChannel < 0)
    {
        stopActiveAction();
        showRefusal (juce::String::fromUTF8 ("측정 입력을 사용할 수 없게 됐습니다."));
        return;
    }

    const auto generation = captureGeneration;
    const std::array<int, 2> physicalInputs {
        pendingMeasurementInputChannel, -1
    };

    auto subsequentSettings = activeTimingSettings;
    subsequentSettings.initialSilenceSeconds = 0.0;
    const auto subsequentTimingSequence = measurements::prepareAcousticTimingSequence (
        device->getCurrentSampleRate(), activeSweep, subsequentSettings);
    if (! subsequentTimingSequence.valid)
    {
        resetCaptureSequenceState();
        showRefusal (juce::String::fromUTF8 ("다중 출력 시간 측정 준비 실패: ")
                                  + subsequentTimingSequence.error);
        return;
    }

    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> safeThis (this);
    juce::String error;
    MeasurementCapturePlan plan;
    plan.route = verificationCapture ? MeasurementSignalRoute::processorCorrectedOutput
        : audioEngine.isProcessorIntegrated() ? MeasurementSignalRoute::processorOutput
                                             : MeasurementSignalRoute::deviceOutput;

    long long batchStartSample = 0;
    for (size_t targetIndex = 0; targetIndex < pendingBatchTargets.size(); ++targetIndex)
    {
        const auto& relativeSchedule = targetIndex == 0
            ? activeTimingSequence.schedule : subsequentTimingSequence.schedule;
        const auto shiftedSchedule = measurements::offsetAcousticTimingSchedule (
            relativeSchedule, batchStartSample);
        if (! shiftedSchedule)
        {
            resetCaptureSequenceState();
            showRefusal (juce::String::fromUTF8 ("다중 출력 측정의 전체 시간이 너무 깁니다."));
            return;
        }

        auto& target = pendingBatchTargets[targetIndex];
        target.timingSchedule = *shiftedSchedule;

        plan.segments.push_back ({ pendingTimingReferencePlaybackChannel,
                                   target.timingSchedule.preMarkerStartSample,
                                   activeTimingSequence.markerSweep.playbackSignal,
                                   1.0f, {}, verificationCapture });
        plan.segments.push_back ({ target.playbackOutputChannel,
                                   target.timingSchedule.targetStartSample,
                                   activeSweep.playbackSignal,
                                   1.0f, pendingVerificationOutputs, false, pendingVerificationChannelGains });
        if (target.timingSchedule.postMarkerStartSample >= 0)
            plan.segments.push_back ({ pendingTimingReferencePlaybackChannel,
                                       target.timingSchedule.postMarkerStartSample,
                                       activeTimingSequence.markerSweep.playbackSignal,
                                       1.0f, {}, verificationCapture });
        batchStartSample = target.timingSchedule.totalCaptureSamples;
    }

    plan.totalCaptureSamples = (int) batchStartSample;
    plan.armSilenceSamples = measurements::resolveMeasurementArmSilenceSamples (
        device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples(), false);
    plan.gainLinear = dbToGain (verificationCapture ? pendingVerificationPlaybackGainDb : gainSlider.getValue());
    plan.inputChannels = physicalInputs;
    if (! checkOutputRouting())
    {
        resetCaptureSequenceState();
        return;
    }
    const auto started = audioEngine.startSegmentedMeasurementCapture (
        std::move (plan),
        [safeThis, generation] (MeasurementCaptureResult result) mutable
        {
            if (safeThis != nullptr)
                safeThis->handleBatchCaptureFinished (std::move (result), generation);
        },
        error,
        this);
    if (! started)
    {
        resetCaptureSequenceState();
        showRefusal (juce::String::fromUTF8 ("측정 시작 실패: ") + error);
        return;
    }

    summaryLabel.setText (verificationCapture
        ? (pendingVerificationOutputs.size() > 1 ? juce::String::fromUTF8 ("입력 ") + (pendingVerificationInputIndex == 0 ? "L" : "R") + juce::String::fromUTF8 (" + 연결된 LFE 검증: ") : juce::String (juce::String::fromUTF8 ("단일 출력 검증: ")))
            + juce::String ((int) pendingVerificationOutputs.size()) + juce::String::fromUTF8 ("개 선택 출력...")
        : juce::String::fromUTF8 ("측정 중: ") + juce::String ((int) pendingBatchTargets.size())
                              + (pendingBatchTargets.size() == 1 ? juce::String::fromUTF8 ("개 출력...") : juce::String::fromUTF8 ("개 출력...")),
                          juce::dontSendNotification);
}

void OmnidirectionalMeasurementComponent::handleBatchCaptureFinished (
    MeasurementCaptureResult result,
    int generation)
{
    if (generation != captureGeneration)
        return;

    if (verificationCapture && (pendingAppliedRevision != audioEngine.getProcessorAppliedRevision()
        || pendingAppliedWorkspaceRevision != roomCorrectionWorkspace->appliedRevision()))
    {
        resetCaptureSequenceState();
        showRefusal (juce::String::fromUTF8 ("검증 결과 폐기: 녹음 중 적용된 시스템이 바뀌었습니다."));
        return;
    }
    pendingVerificationLimited = result.outputProtectionTriggered || result.clipLatched[0]
        || result.nonFiniteInputSamples[0] > 0 || result.armedNonFiniteInputSamples[0] > 0;
    // Corrected verification retains its existing limited-result diagnostics.
    // Raw captures must not replace a qualified plant after sanitised input or
    // output limiting has changed the measured transfer function.
    if (! verificationCapture && result.succeeded())
    {
        const auto problem = measurement_ui::captureQualityProblem (result);
        if (problem.isNotEmpty()) result.error = problem;
    }
    if (! result.succeeded())
    {
        workflowProblem = result.error.isNotEmpty() ? result.error
            : juce::String (juce::String::fromUTF8 ("녹음된 입력 버퍼가 불완전합니다. 다시 측정하세요."));
        if (verificationCapture)
        {
            resetCaptureSequenceState();
            summaryLabel.setText (juce::String::fromUTF8 ("검증 실패: ") + result.error, juce::dontSendNotification);
            return;
        }
        for (const auto& target : pendingBatchTargets)
        {
            const auto previous = std::find_if (
                captures.begin(), captures.end(), [&target] (const CaptureRecord& record)
                {
                    return record.routingOutputIndex == target.routingOutputIndex;
                });
            const auto hasPriorValidResult = previous != captures.end()
                && usableTimingForOutput (previous->acousticTiming, previous->outputRole);
            const auto decision = measurements::decideOmnidirectionalMeasurementInstall (
                false, false, measurements::AcousticTimingStatus::unavailable,
                hasPriorValidResult);
            measurements::setOmnidirectionalTimingUnresolved (
                unresolvedTimingOutputs, target.routingOutputIndex, decision.unresolved);
            timingFailures.push_back (
                juce::String::fromUTF8("출력 ") + juce::String (target.routingOutputIndex + 1)
                + juce::String::fromUTF8 (": 측정 실패: ") + result.error
                + (hasPriorValidResult ? juce::String::fromUTF8 (" 이전 유효 결과는 유지됩니다.") : ""));
        }
        resetCaptureSequenceState();
        summaryLabel.setText (juce::String::fromUTF8 ("측정 실패: ") + result.error, juce::dontSendNotification);
        return;
    }

    if (! audioEngine.beginMeasurementPostProcessing (this))
    {
        resetCaptureSequenceState();
        showRefusal (
            juce::String::fromUTF8 ("다른 측정이 진행 중이어서 분석을 시작하지 못했습니다."));
        return;
    }

    captureAnalysisInFlight = true;
    updateWorkflowHeader();
    summaryLabel.setText (juce::String::fromUTF8 ("분석 중: ") + juce::String ((int) pendingBatchTargets.size())
                              + (pendingBatchTargets.size() == 1 ? juce::String::fromUTF8 ("개 출력...") : juce::String::fromUTF8 ("개 출력...")),
                          juce::dontSendNotification);
    captureAnalysisPool.addJob (
        new BatchCaptureAnalysisJob (
            juce::Component::SafePointer<OmnidirectionalMeasurementComponent> (this),
            generation,
            std::move (result),
            pendingBatchTargets,
            activeTimingSequence.markerSweep,
            activeSweep,
            activeProcessingOptions,
            roomCorrectionWorkspace->microphoneCalibration(), activeTimingSettings),
        true);
}

void OmnidirectionalMeasurementComponent::handleBatchAnalysisFinished (
    std::vector<CaptureAnalysisResult> analysedTargets,
    int generation)
{
    if (generation != captureGeneration)
        return;

    if (verificationCapture)
    {
        const auto installed = analysedTargets.size() == 1 && installVerificationResult (analysedTargets.front());
        resetCaptureSequenceState();
        if (installed) previewPlot->requestAutoViewForNextDataChange();
        updatePreview();
        updateSummary();
        return;
    }
    auto lastRoutingOutput = -1;
    auto installedAnyResult = false;
    for (auto& analysed : analysedTargets)
    {
        lastRoutingOutput = analysed.routingOutputIndex;
        installedAnyResult = installCaptureAnalysisResult (analysed)
                          || installedAnyResult;
    }

    std::sort (captures.begin(), captures.end(), [] (const CaptureRecord& left,
                                                      const CaptureRecord& right)
    {
        return left.routingOutputIndex < right.routingOutputIndex;
    });
    rebuildCapturedChannelChoices (lastRoutingOutput);
    resetCaptureSequenceState();
    if (installedAnyResult)
        previewPlot->requestAutoViewForNextDataChange();
    updatePreview();
}

void OmnidirectionalMeasurementComponent::handleBatchAnalysisProgress (
    int completed,
    int total,
    int generation)
{
    if (generation != captureGeneration || ! captureActive)
        return;

    summaryLabel.setText (juce::String::fromUTF8 ("출력 분석 중: ") + juce::String (completed)
                              + juce::String::fromUTF8(" / 전체 ") + juce::String (total) + "...",
                          juce::dontSendNotification);
}

bool OmnidirectionalMeasurementComponent::installVerificationResult (CaptureAnalysisResult& analysed)
{
    if ((audioEngine.processorResponseCalibrationIdentityProvider && ! measurements::responseCalibrationMatches (
            analysed.responseCalibrationIdentity, audioEngine.processorResponseCalibrationIdentityProvider()))
        || pendingDeviceLifecycleGeneration != audioEngine.getAudioDeviceLifecycleGeneration()
        || pendingTopologyIdentifier != audioEngine.getProcessorOutputTopologyIdentifier()
        || pendingMeasurementPositionId != roomCorrectionWorkspace->measurementPositionId()
        || pendingMeasurementInputIdentity != roomCorrectionWorkspace->measurementInputIdentity()
        || pendingAppliedRevision != audioEngine.getProcessorAppliedRevision()
        || pendingAppliedWorkspaceRevision != roomCorrectionWorkspace->appliedRevision()
        || analysed.capturedOutputChannelCount != processorTargetOutputCount
        || analysed.capturedOutputRoles != processorTargetRoles
        || ! analysed.pass.available || ! analysed.targetSliceAvailable
        || ! usableTimingForOutput (analysed.timing, analysed.outputRole)
        || (analysed.timing.status == measurements::AcousticTimingStatus::referenceAligned
            && pendingVerificationOutputs.size() != 1)
        || analysed.pass.finalResponses[0].empty()
        || ! std::all_of (analysed.pass.finalResponses[0].begin(), analysed.pass.finalResponses[0].end(),
                          [] (float sample) { return std::isfinite (sample); }))
    {
        verificationStatus = juce::String::fromUTF8 ("검증 결과 폐기: 설정이 바뀌었거나 유효한 응답/시간을 복원하지 못했습니다.");
        return false;
    }
    measurements::MeasurementPath path;
    path.key = { { measurements::MeasurementTargetDomain::hardwareOutput, analysed.routingOutputIndex },
                 measurements::MeasurementReceiverRole::omnidirectionalMicrophone };
    path.stableLabel = pendingVerificationOutputs.size() > 1
        ? "Unit " + juce::String (pendingVerificationInputIndex == 0 ? "L" : "R") + " + routed LFE verification" : juce::String ("Single-output correction verification");
    path.sampleRate = analysed.pass.sampleRate;
    path.routingOutputIndex = analysed.routingOutputIndex;
    path.playbackOutputChannel = analysed.playbackOutputChannel;
    path.physicalMicChannel = analysed.measurementInputChannel;
    path.outputRole = analysed.outputRole;
    path.capturedOutputChannelCount = analysed.capturedOutputChannelCount;
    path.capturedOutputRoles = analysed.capturedOutputRoles;
    path.capturedTopologyIdentifier = pendingTopologyIdentifier;
    path.responseCalibrationIdentity = analysed.responseCalibrationIdentity;
    path.measurementPositionId = pendingMeasurementPositionId;
    path.capturedUtc = juce::Time::getCurrentTime().toISO8601 (true);
    path.impulseSamples = std::move (analysed.pass.finalResponses[0]);
    path.sweepRangeHz = analysed.pass.sweepRangeHz;
    path.validatedDirectPeakSample = analysed.timing.status == measurements::AcousticTimingStatus::referenceAligned
        ? -1 : juce::jlimit (0, (int) path.impulseSamples.size() - 1,
            analysed.pass.directPeakSample - analysed.pass.cropStartSample);
    path.acousticTiming.status = analysed.timing.status;
    path.acousticTiming.referenceOutputIndex = pendingTimingReferenceOutputIndex;
    path.acousticTiming.relativeDelaySamples = analysed.timing.relativeDelaySamples;
    path.acousticTiming.relativeDelayMs = analysed.timing.relativeDelayMs;
    path.acousticTiming.confidence = analysed.timing.confidence;
    path.acousticTiming.snrDb = analysed.timing.snrDb;
    path.acousticTiming.referenceOriginSample = analysed.timing.referenceOriginSample - analysed.pass.cropStartSample;
    path.acousticTiming.clockDriftAvailable = analysed.timing.clockDriftAvailable;
    path.acousticTiming.clockDriftPpm = analysed.timing.clockDriftPpm;
    path.acousticTiming.message = analysed.timing.warning;
    if (analysed.timing.status == measurements::AcousticTimingStatus::referenceAligned)
        path.impulseWindow = {};
    path.verificationOutputChannels = pendingVerificationOutputs;
    path.verificationAppliedRevision = pendingAppliedRevision;
    path.verificationLimited = pendingVerificationLimited;
    path.verificationNote = pendingVerificationLimited
        ? juce::String::fromUTF8 ("제한됨: 입력이 한계에 도달했거나 출력 보호가 작동했습니다. 재생 레벨을 낮추고 다시 검증하세요.")
        : juce::String::fromUTF8 ("하드웨어 출력의 보정·게인·지연·보호를 거쳐 측정했습니다. 전체 입력 EQ·XTC·공간 처리는 포함하지 않습니다.");
    path.verificationNote += verificationExcitationDescription();
    if (analysed.timing.status == measurements::AcousticTimingStatus::referenceAligned)
        path.verificationNote += juce::String::fromUTF8 (" 기준 스피커에 맞춘 응답이라 직접음 도착 시간과 거리는 알 수 없습니다.");
    measurements::RoomCorrectionWorkspace::Snapshot snapshot;
    snapshot.measurementPositionId = pendingMeasurementPositionId;
    snapshot.measurementInputIdentity = pendingMeasurementInputIdentity;
    snapshot.microphoneCalibration = roomCorrectionWorkspace->microphoneCalibration();
    juce::String error;
    if (! snapshot.measurements.replaceTarget (path.key.target, { path }, error))
    {
        verificationStatus = juce::String::fromUTF8 ("검증을 저장하지 못했습니다: ") + error;
        return false;
    }
    roomCorrectionWorkspace->setVerificationSnapshot (std::move (snapshot), pendingAppliedWorkspaceRevision);
    verificationStatus = juce::String::fromUTF8 ("선택한 출력 검증 완료");
    for (const auto output : pendingVerificationOutputs) verificationStatus += " " + juce::String (output + 1);
    verificationStatus += ". " + path.verificationNote;
    return true;
}

bool OmnidirectionalMeasurementComponent::installCaptureAnalysisResult (
    CaptureAnalysisResult& analysed)
{
    if ((audioEngine.processorResponseCalibrationIdentityProvider && ! measurements::responseCalibrationMatches (
            analysed.responseCalibrationIdentity, audioEngine.processorResponseCalibrationIdentityProvider()))
        || pendingDeviceLifecycleGeneration != audioEngine.getAudioDeviceLifecycleGeneration()
        || pendingTopologyIdentifier != audioEngine.getProcessorOutputTopologyIdentifier()
        || pendingMeasurementPositionId != roomCorrectionWorkspace->measurementPositionId()
        || pendingMeasurementInputIdentity != roomCorrectionWorkspace->measurementInputIdentity()
        || analysed.capturedOutputChannelCount != processorTargetOutputCount
        || analysed.capturedOutputRoles != processorTargetRoles)
    {
        timingFailures.push_back (juce::String::fromUTF8("출력 ") + juce::String (analysed.routingOutputIndex + 1)
            + juce::String::fromUTF8 (": 장치, 출력 배치 또는 마이크 위치가 바뀌었습니다. 이전 측정은 유지됩니다."));
        measurements::setOmnidirectionalTimingUnresolved (
            unresolvedTimingOutputs, analysed.routingOutputIndex, true);
        return false;
    }
    lastInputAnalysisFailure = ! analysed.pass.available
        ? juce::String::fromUTF8 ("분석 실패: ") + analysed.pass.error : juce::String();
    const auto routingOutput = analysed.routingOutputIndex;
    if (analysed.timing.status == measurements::AcousticTimingStatus::referenceAligned
        && ! usableTimingForOutput (analysed.timing, analysed.outputRole))
    {
        measurements::setOmnidirectionalTimingUnresolved (unresolvedTimingOutputs, routingOutput, true);
        timingFailures.push_back (juce::String::fromUTF8("출력 ") + juce::String (routingOutput + 1)
            + juce::String::fromUTF8 (": 기준 정렬 시간에는 LFE 출력과 유효한 기준 시간이 필요합니다. 이전 결과는 유지됩니다."));
        return false;
    }
    auto previous = std::find_if (captures.begin(), captures.end(), [routingOutput] (const CaptureRecord& record)
    {
        return record.routingOutputIndex == routingOutput;
    });
    const auto hasPriorValidResult = previous != captures.end()
        && usableTimingForOutput (previous->acousticTiming, previous->outputRole);

    const auto usableIr = analysed.pass.available && ! analysed.pass.finalResponses[0].empty()
        && std::all_of (analysed.pass.finalResponses[0].begin(), analysed.pass.finalResponses[0].end(),
                        [] (float value) { return std::isfinite (value); });
    const auto installDecision = measurements::decideOmnidirectionalMeasurementInstall (
        analysed.targetSliceAvailable,
        usableIr,
        analysed.timing.status,
        hasPriorValidResult);
    measurements::setOmnidirectionalTimingUnresolved (
        unresolvedTimingOutputs, routingOutput, installDecision.unresolved
            || ! usableIr || ! usableTimingForOutput (analysed.timing, analysed.outputRole));
    if (installDecision.action == measurements::OmnidirectionalMeasurementInstallAction::preserveExistingValid
        || ! usableIr)
    {
        const auto failure = ! analysed.targetSliceAvailable
            ? juce::String::fromUTF8 ("대상 시간 범위가 녹음을 벗어납니다.")
            : ! usableIr ? juce::String::fromUTF8 ("IR 처리 실패: ") + analysed.pass.error
            : analysed.timing.failureReason;
        timingFailures.push_back (juce::String::fromUTF8("출력 ") + juce::String (routingOutput + 1) + ": " + failure
                                  + (hasPriorValidResult ? juce::String::fromUTF8 (" 이전 유효 결과는 유지됩니다.") : ""));
        return false;
    }

    if (! usableTimingForOutput (analysed.timing, analysed.outputRole))
        timingFailures.push_back (juce::String::fromUTF8("출력 ") + juce::String (routingOutput + 1) + ": "
                                  + analysed.timing.failureReason
                                  + juce::String::fromUTF8 (" 검토용 원본 응답을 유지합니다. 보정 설계와 적용에는 유효한 시간으로 다시 측정해야 합니다."));

    measurements::ImpulseWindowSettings impulseWindow;
    auto visible = true;
    auto selectedForExport = true;
    if (previous != captures.end())
    {
        impulseWindow = previous->impulseWindow;
        visible = previous->visible;
        selectedForExport = previous->selectedForExport;
    }

    CaptureRecord record;
    record.capturedTopologyIdentifier = pendingTopologyIdentifier;
    record.responseCalibrationIdentity = analysed.responseCalibrationIdentity;
    record.measurementPositionId = pendingMeasurementPositionId;
    record.capturedUtc = juce::Time::getCurrentTime().toISO8601 (true);
    record.playbackOutputChannel = analysed.playbackOutputChannel;
    record.routingOutputIndex = routingOutput;
    record.measurementInputChannel = analysed.measurementInputChannel;
    record.outputRole = analysed.outputRole;
    record.capturedOutputChannelCount =
        analysed.capturedOutputChannelCount;
    record.capturedOutputRoles =
        std::move (analysed.capturedOutputRoles);
    record.topologyStale = captureTopologyIsStale (record);
    record.visible = visible;
    record.selectedForExport = selectedForExport;
    record.pass = std::move (analysed.pass);
    if (analysed.timing.status == measurements::AcousticTimingStatus::referenceAligned)
        record.pass.directPeakSample = -1;
    record.acousticTiming.status = analysed.timing.status;
    record.acousticTiming.referenceOutputIndex = pendingTimingReferenceOutputIndex;
    record.acousticTiming.relativeDelaySamples = analysed.timing.relativeDelaySamples;
    record.acousticTiming.relativeDelayMs = analysed.timing.relativeDelayMs;
    record.acousticTiming.confidence = analysed.timing.confidence;
    record.acousticTiming.snrDb = analysed.timing.snrDb;
    record.acousticTiming.referenceOriginSample = analysed.timing.referenceOriginSample - record.pass.cropStartSample;
    record.acousticTiming.clockDriftAvailable = analysed.timing.clockDriftAvailable;
    record.acousticTiming.clockDriftPpm = analysed.timing.clockDriftPpm;
    record.acousticTiming.message = analysed.timing.warning.isNotEmpty()
        ? analysed.timing.warning : analysed.timing.failureReason;
    record.impulseWindow = analysed.timing.status == measurements::AcousticTimingStatus::referenceAligned
        ? measurements::ImpulseWindowSettings {} : impulseWindow;
    if (! updateResultTarget (record))
        return false;
    // Only the final response is used from here on. The recordings are large.
    record.pass.rawInputs = {};
    record.pass.deconvolvedResponses = {};
    record.pass.finalResponses[1] = {};
    if (const auto* installed = resultSet().findPath ({
        { measurements::MeasurementTargetDomain::hardwareOutput, routingOutput },
        measurements::MeasurementReceiverRole::omnidirectionalMicrophone }))
        record.sourceAnalysisRevision = installed->analysisRevision;
    if (previous != captures.end()) *previous = std::move (record); else captures.push_back (std::move (record));
    if (! roomCorrectionWorkspace->hasInitialisedTargetCurve()
        && analysed.initialTargetLevel.has_value()
        && usableTimingForOutput (analysed.timing, analysed.outputRole)
        && analysed.targetLevelCalibration == roomCorrectionWorkspace->microphoneCalibration())
    {
        auto target = measurements::TargetCurveModel::makeFlat();
        target.targetLevelDb = *analysed.initialTargetLevel;
        juce::String error;
        roomCorrectionWorkspace->setTargetCurve (std::move (target), error);
    }
    return true;
}

void OmnidirectionalMeasurementComponent::stopActiveAction()
{
    if (selectedExportInFlight)
    {
        summaryLabel.setText (juce::String::fromUTF8 ("고정된 측정 결과를 저장 중입니다. WAV/JSON 저장은 중단할 수 없습니다. 기존 응답은 유지됩니다."), juce::dontSendNotification);
        return;
    }
    ++captureGeneration;
    // Completion remains owned by the workflow between the realtime callback
    // marking it pending and the message thread dispatching it. An explicit
    // Stop must clear that pending callback as well as an actively recording
    // capture, otherwise the incremented generation can strand the lease.
    audioEngine.cancelMeasurementCapture (this);
    captureAnalysisPool.removeAllJobs (true, 0);
    timingFailures.clear();
    resetCaptureSequenceState();
    updateSummary();
}

void OmnidirectionalMeasurementComponent::updateLiveLevel (float rmsDbfs, float peakDbfs, bool clipped)
{
    liveMonitor->updateLevels ({ { rmsDbfs, peakDbfs, clipped } });
}

int OmnidirectionalMeasurementComponent::getSelectedDiagnosticInputChannel() const
{
    const auto index = measurementInputBox.getSelectedId() - 1;
    return juce::isPositiveAndBelow (index, (int) activeInputPhysicalChannels.size())
        ? activeInputPhysicalChannels[(size_t) index] : -1;
}

void OmnidirectionalMeasurementComponent::resetLiveLevel()
{
    liveMonitor->clear();
}

void OmnidirectionalMeasurementComponent::setOutputRoutingProvider (std::function<RoutingState()> provider)
{
    outputRoutingProvider = std::move (provider);
    if (! outputRoutingProvider)
    {
        outputPreviewGainsDb.clear();
        outputSpeakerPositions.clear();
        outputPreviewRoles.clear();
        previewPlot->setOutputDisplayGains ({});
    }
    refreshOutputRouting();
    updateFixedTimingReference();
    refreshOutputDisplayLabels();
}

void OmnidirectionalMeasurementComponent::refreshOutputRouting()
{
    if (! audioEngine.isProcessorIntegrated() || ! outputRoutingProvider) return;
    const auto state = outputRoutingProvider();
    std::vector<double> gains;
    std::vector<juce::String> positions;
    std::vector<OutputRole> roles;
    gains.reserve (state.outputChannels.size());
    positions.reserve (state.outputChannels.size());
    roles.reserve (state.outputChannels.size());
    for (const auto& output : state.outputChannels)
    {
        gains.push_back (std::isfinite (output.dsp.gainDb) ? output.dsp.gainDb : 0.0);
        positions.push_back (output.speakerPosition.trim());
        roles.push_back (output.role);
    }
    const auto layoutChanged = positions != outputSpeakerPositions || roles != outputPreviewRoles;
    if (gains != outputPreviewGainsDb)
    {
        outputPreviewGainsDb = std::move (gains);
        previewPlot->setOutputDisplayGains (outputPreviewGainsDb);
    }
    if (layoutChanged)
    {
        outputSpeakerPositions = std::move (positions);
        outputPreviewRoles = std::move (roles);
        updateFixedTimingReference();
        refreshOutputDisplayLabels();
    }
}

juce::String OmnidirectionalMeasurementComponent::outputDisplayLabel (
    int output, OutputRole role, bool topologyStale) const
{
    auto label = juce::String::fromUTF8("출력 ") + juce::String (output + 1);
    // Historical captures cannot inherit a new assignment when their topology no longer matches.
    const auto position = ! topologyStale && juce::isPositiveAndBelow (output, (int) outputSpeakerPositions.size())
        ? outputSpeakerPositions[(size_t) output] : juce::String();
    if (position.isNotEmpty()) label += " - " + position;
    if (position.isEmpty() || role != OutputRole::speaker)
        label += " (" + toDisplayString (role) + ")";
    if (topologyStale) label += juce::String::fromUTF8 (" (이전 출력 구성)");
    return label;
}

void OmnidirectionalMeasurementComponent::refreshOutputDisplayLabels()
{
    // JUCE changes the popup item text only; restore each selected ID afterwards
    // so its displayed text and getSelectedId() remain consistent.
    const auto selectedOutput = outputBox.getSelectedId();
    const auto selectedTarget = targetOutputBox.getSelectedId();
    const auto selectedCapture = capturedChannelBox.getSelectedId();
    if (audioEngine.isProcessorIntegrated())
        for (size_t index = 0; index < availablePlaybackChannels.size(); ++index)
        {
            const auto output = availablePlaybackChannels[index];
            if (juce::isPositiveAndBelow (output, (int) processorTargetRoles.size())
                && outputBox.indexOfItemId ((int) index + 2) >= 0)
                outputBox.changeItemText ((int) index + 2,
                    juce::String::fromUTF8 ("하드웨어 ") + outputDisplayLabel (output, processorTargetRoles[(size_t) output]));
        }
    for (int output = 0; output < processorTargetOutputCount; ++output)
        targetOutputBox.changeItemText (output + 1,
            "SPARC " + outputDisplayLabel (output, processorTargetRoles[(size_t) output]));
    for (size_t index = 0; index < captures.size(); ++index)
    {
        const auto& capture = captures[index];
        capturedChannelBox.changeItemText ((int) index + 2,
            outputDisplayLabel (capture.routingOutputIndex, capture.outputRole, capture.topologyStale));
    }
    outputBox.setSelectedId (selectedOutput, juce::dontSendNotification);
    targetOutputBox.setSelectedId (selectedTarget, juce::dontSendNotification);
    capturedChannelBox.setSelectedId (selectedCapture, juce::dontSendNotification);
    rebuildMeasurementOutputTiles();
    // Coalesce the summary and plot legend update outside visibility/tab callbacks.
    lastPreviewWorkspacePlotRevision.reset();
    workspaceRefreshPending = true;
    if (isShowing()) triggerAsyncUpdate();
}

void OmnidirectionalMeasurementComponent::updateFixedTimingReference()
{
    if (! audioEngine.isProcessorIntegrated()) return;
    const auto& roles = outputRoutingProvider ? outputPreviewRoles : processorTargetRoles;
    const auto anyNamed = std::any_of (outputSpeakerPositions.begin(), outputSpeakerPositions.end(),
        [] (const auto& position) { return position.isNotEmpty(); });
    auto reference = -1;
    for (int output = 0; output < (int) roles.size(); ++output)
    {
        if (roles[(size_t) output] != OutputRole::speaker) continue;
        const auto namedFl = juce::isPositiveAndBelow (output, (int) outputSpeakerPositions.size())
            && outputSpeakerPositions[(size_t) output].equalsIgnoreCase ("FL");
        if (! anyNamed || namedFl)
        {
            if (reference >= 0) { reference = -1; break; } // Ambiguous named FL is not a valid reference.
            reference = output;
            if (! anyNamed) break; // Legacy layouts without identities infer the first speaker.
        }
    }
    if (reference != timingReferenceOutputIndex)
    {
        timingReferenceOutputIndex = reference;
        loadTimingReferenceDistance();
    }
    timingReferenceOutputLabel.setText (juce::String::fromUTF8("타이밍 기준 (FL)"), juce::dontSendNotification);
    timingReferenceOutputBox.clear (juce::dontSendNotification);
    if (reference >= 0)
        timingReferenceOutputBox.addItem (juce::String::fromUTF8("FL - 장치 출력 ") + juce::String (reference + 1), reference + 2);
    timingReferenceOutputBox.setTextWhenNothingSelected (juce::String::fromUTF8("출력 채널 배정에서 FL을 지정하세요"));
    timingReferenceOutputBox.setTextWhenNoChoicesAvailable (juce::String::fromUTF8("출력 채널 배정에서 FL을 지정하세요"));
    timingReferenceOutputBox.setSelectedId (reference >= 0 ? reference + 2 : 0, juce::dontSendNotification);
    timingReferenceOutputBox.setEnabled (false);
    timingReferenceOutputBox.setTooltip (juce::String::fromUTF8("FL은 고정 음향 시간 기준입니다. 재생 구성 → 출력 채널 배정에서 지정하세요."));
}

void OmnidirectionalMeasurementComponent::syncAudioState()
{
    validateInlineFeatureEditor();
    if (isShowing()) refreshOutputRouting();
    if ((levelCheckActive || (captureActive && ! captureAnalysisInFlight))
        && ! audioEngine.isMeasurementSessionBusy())
    {
        const auto stoppedAction = levelCheckActive ? juce::String (juce::String::fromUTF8 ("레벨 확인"))
                                                   : juce::String (juce::String::fromUTF8("측정"));
        resetCaptureSequenceState();
        summaryLabel.setText (stoppedAction
                                  + juce::String::fromUTF8 (" 중지: 오디오 장치가 연결 해제되거나 다시 시작되거나 녹음을 취소했습니다."),
                              juce::dontSendNotification);
    }

    if (! isActionActive())
        setSharedSessionBusy (audioEngine.isMeasurementWorkflowBusy()
                              && ! measurementWorkflowLeaseHeld);
}

bool OmnidirectionalMeasurementComponent::handleShortcutKeyPress (const juce::KeyPress& key)
{
    if (selectedExportInFlight && (key == juce::KeyPress::escapeKey
        || key == juce::KeyPress::returnKey || key == juce::KeyPress::spaceKey
        || key.getTextCharacter() == 'm' || key.getTextCharacter() == 'M'))
    {
        stopActiveAction();
        return true;
    }
    if (key == juce::KeyPress::escapeKey && (captureActive || levelCheckActive)) { stopActiveAction(); return true; }
    const auto character = key.getTextCharacter();
    if (key == juce::KeyPress::returnKey || key == juce::KeyPress::spaceKey
        || character == 'm' || character == 'M')
    {
        if (captureActive || levelCheckActive) stopActiveAction(); else beginCapture();
        return true;
    }
    return false;
}

juce::String OmnidirectionalMeasurementComponent::captureLabel (const CaptureRecord& record) const
{
    const auto microphone = juce::String::fromUTF8 ("마이크 입력 ") + juce::String (record.measurementInputChannel + 1);

    return outputDisplayLabel (record.routingOutputIndex, record.outputRole, record.topologyStale)
         + " | " + microphone;
}

void OmnidirectionalMeasurementComponent::rebuildCapturedChannelChoices (int selectRoutingOutput)
{
    capturedChannelBox.clear (juce::dontSendNotification);
    capturedChannelBox.addItem (juce::String::fromUTF8("측정된 모든 경로 (전체 편집)"), 1);
    auto selectedId = captures.empty() ? 0 : 1;
    for (size_t index = 0; index < captures.size(); ++index)
    {
        const auto& capture = captures[index];
        capturedChannelBox.addItem (outputDisplayLabel (
                                        capture.routingOutputIndex, capture.outputRole, capture.topologyStale),
                                    (int) index + 2);
        if (captures[index].routingOutputIndex == selectRoutingOutput) selectedId = (int) index + 2;
    }
    capturedChannelBox.setSelectedId (selectedId);
}

OmnidirectionalMeasurementComponent::CaptureRecord* OmnidirectionalMeasurementComponent::selectedRecord() noexcept
{
    const auto index = capturedChannelBox.getSelectedId() - 2;
    return juce::isPositiveAndBelow (index, (int) captures.size()) ? &captures[(size_t) index] : nullptr;
}

const OmnidirectionalMeasurementComponent::CaptureRecord* OmnidirectionalMeasurementComponent::selectedRecord() const noexcept
{
    const auto index = capturedChannelBox.getSelectedId() - 2;
    return juce::isPositiveAndBelow (index, (int) captures.size()) ? &captures[(size_t) index] : nullptr;
}

std::vector<measurement_ui::MeasurementPathSelectionItem>
OmnidirectionalMeasurementComponent::resultPathSelectionItems (bool forExport) const
{
    std::vector<measurement_ui::MeasurementPathSelectionItem> items;
    items.reserve (captures.size());
    for (const auto& capture : captures)
    {
        const auto key = measurements::MeasurementPathKey {
            { measurements::MeasurementTargetDomain::hardwareOutput, capture.routingOutputIndex },
            measurements::MeasurementReceiverRole::omnidirectionalMicrophone
        };
        const auto* path = resultSet().findPath (key);
        if (path == nullptr)
            continue;
        items.push_back ({ key, captureLabel (capture),
                           forExport ? path->selectedForExport : path->visible });
    }
    return items;
}

void OmnidirectionalMeasurementComponent::showResultPathSelectionMenu (bool forExport,
                                                                         juce::Component& target)
{
    if (isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy()
        || ! captureConfigurationEnabled)
    {
        measurement_ui::dismissMeasurementPathSelectionMenu (target);
        updateResultControls();
        return;
    }

    const auto generation = captureGeneration;
    const auto sessionGeneration = audioEngine.getMeasurementSessionGeneration();
    const auto workspaceChangeRevision = roomCorrectionWorkspace->changeRevision();
    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> safeThis (this);
    measurement_ui::showMeasurementPathSelectionMenu (
        target, resultPathSelectionItems (forExport),
        [safeThis, generation, sessionGeneration, workspaceChangeRevision, forExport]
        (const std::vector<measurements::MeasurementPathKey>& keys, bool selected)
        {
            if (safeThis == nullptr)
                return;
            if (safeThis->isActionActive() || safeThis->sharedSessionBusy
                || safeThis->audioEngine.isMeasurementWorkflowBusy()
                || ! safeThis->captureConfigurationEnabled
                || safeThis->captureGeneration != generation
                || safeThis->audioEngine.getMeasurementSessionGeneration() != sessionGeneration
                || safeThis->roomCorrectionWorkspace->changeRevision() != workspaceChangeRevision)
            {
                safeThis->summaryLabel.setText (
                    juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 경로 선택을 바꾸지 않았습니다."),
                    juce::dontSendNotification);
                safeThis->updateResultControls();
                return;
            }
            safeThis->applyResultPathSelection (keys, forExport, selected);
        });
}

void OmnidirectionalMeasurementComponent::applyResultPathSelection (
    const std::vector<measurements::MeasurementPathKey>& keys,
    bool forExport,
    bool selected)
{
    for (const auto& key : keys)
    {
        const auto* path = resultSet().findPath (key);
        if (path == nullptr)
            continue;
        const auto matchingCapture = std::find_if (
            captures.begin(), captures.end(), [&key] (const CaptureRecord& capture)
            {
                return capture.routingOutputIndex == key.target.logicalIndex;
            });
        if (matchingCapture == captures.end())
            continue;

        matchingCapture->visible = forExport ? path->visible : selected;
        matchingCapture->selectedForExport = forExport ? selected : path->selectedForExport;
        roomCorrectionWorkspace->setPathFlags (key,
                                               matchingCapture->visible,
                                               matchingCapture->selectedForExport);
        if (! forExport)
            previewPlot->setSeriesVisible (measurements::measurementPathStableId (key), selected);
    }
    updateSummary();
}

void OmnidirectionalMeasurementComponent::updateResultControls()
{
    const auto showItems = resultPathSelectionItems (false);
    const auto exportItems = resultPathSelectionItems (true);
    const auto selectedForExport = (int) std::count_if (
        exportItems.begin(), exportItems.end(), [] (const auto& item) { return item.selected; });
    resultsControls.setPathSummaries (
        measurement_ui::describeMeasurementPathSelection (showItems),
        measurement_ui::describeMeasurementPathSelection (exportItems));
    resultsControls.setAvailability (
        isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy()
            || ! captureConfigurationEnabled,
        (int) exportItems.size(), selectedForExport, false);
}

bool OmnidirectionalMeasurementComponent::updateResultTarget (const CaptureRecord& record)
{
    const auto target = measurements::MeasurementTargetKey {
        measurements::MeasurementTargetDomain::hardwareOutput,
        record.routingOutputIndex
    };
    measurements::MeasurementPath path;
    path.key = { target, measurements::MeasurementReceiverRole::omnidirectionalMicrophone };
    path.stableLabel = captureLabel (record);
    path.sampleRate = record.pass.sampleRate;
    path.playbackOutputChannel = record.playbackOutputChannel;
    path.routingOutputIndex = record.routingOutputIndex;
    path.physicalMicChannel = record.measurementInputChannel;
    path.outputRole = record.outputRole;
    path.capturedTopologyIdentifier = record.capturedTopologyIdentifier;
    path.responseCalibrationIdentity = record.responseCalibrationIdentity;
    path.measurementPositionId = record.measurementPositionId;
    path.capturedUtc = record.capturedUtc;
    path.capturedOutputChannelCount = record.capturedOutputChannelCount;
    path.capturedOutputRoles = record.capturedOutputRoles;
    path.impulseSamples = record.pass.finalResponses[0];
    path.sweepRangeHz = record.pass.sweepRangeHz;
    if (record.acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned)
        path.validatedDirectPeakSample = -1;
    else if (! path.impulseSamples.empty())
        path.validatedDirectPeakSample = juce::jlimit (
            0,
            (int) path.impulseSamples.size() - 1,
            record.pass.directPeakSample - record.pass.cropStartSample);
    path.acousticTiming = record.acousticTiming;
    path.impulseWindow = record.impulseWindow;
    path.visible = record.visible;
    path.selectedForExport = record.selectedForExport;
    juce::String error;
    std::vector<measurements::MeasurementPath> replacement;
    replacement.push_back (std::move (path));
    if (roomCorrectionWorkspace->replaceTarget (target, std::move (replacement), error))
    {
        roomCorrectionWorkspace->setPathFlags (
            { target, measurements::MeasurementReceiverRole::omnidirectionalMicrophone },
            record.visible,
            record.selectedForExport);
        return true;
    }
    summaryLabel.setText (juce::String::fromUTF8 ("측정 결과 목록 갱신 실패: ") + error, juce::dontSendNotification);
    return false;
}

void OmnidirectionalMeasurementComponent::updateSummary()
{
    juce::String text;
    if (captures.empty())
    {
        text = juce::String::fromUTF8 ("선택한 마이크 입력으로 측정할 스피커와 LFE 출력을 선택하세요. ") +
               juce::String::fromUTF8 ("선택하지 않은 측정은 유지됩니다. 시간 기준은 선택하지 않아도 마커를 재생합니다.\n\n");
        text += audioEngine.isProcessorIntegrated()
            ? juce::String::fromUTF8 ("각 선택된 SPARC 최종 출력에 스윕을 직접 보냅니다. 측정 중 일반 재생 오디오와 기존 출력별 처리는 우회합니다.\n\n")
            : juce::String::fromUTF8 ("재생 출력은 측정 장치 채널이며 적용 대상은 SPARC DSP 하드웨어 출력 슬롯입니다. 가상 케이블을 사용하면 서로 다를 수 있습니다.\n\n");
        text += juce::String::fromUTF8 ("필터 설계와 적용은 룸 보정 > 보정에서 할 수 있습니다.");
        if (! timingFailures.empty())
        {
            text += juce::String::fromUTF8 ("\n\n시간 측정 실패:\n");
            for (const auto& failure : timingFailures)
                text += "  " + failure + "\n";
        }
    }
    else
    {
        text += juce::String::fromUTF8 ("IR 피크 시간에는 장치, DSP, 공간 지연이 포함됩니다. 거리는 지연 환산값이며 실제 물리 거리를 보장하지 않습니다.\n\n");
        const auto measurementPreferences = appStateStore.loadMeasurementPreferences();
        for (const auto& capture : captures)
        {
            text += outputDisplayLabel (
                capture.routingOutputIndex, capture.outputRole, capture.topologyStale);
            text += juce::String::fromUTF8 (" | 마이크 입력 ") + juce::String (capture.measurementInputChannel + 1);
            if (! audioEngine.isProcessorIntegrated())
                text += juce::String::fromUTF8 (" | 장치 채널 ") + juce::String (capture.playbackOutputChannel + 1);
            text += "\n";
            if(audioEngine.processorResponseCalibrationIdentityProvider && !measurements::responseCalibrationMatches(
                capture.responseCalibrationIdentity,audioEngine.processorResponseCalibrationIdentityProvider()))
                text += juce::String::fromUTF8("  스피커 보정 변경 · 현재 설정으로 다시 측정하세요.\n");
            if (capture.measurementPositionId != roomCorrectionWorkspace->measurementPositionId())
                text += juce::String::fromUTF8 ("  마이크 위치나 입력 변경 · 보정하려면 다시 측정하세요.\n");
            const auto& timing = capture.acousticTiming;
            text += juce::String::fromUTF8 ("  시간 ") + measurements::toDisplayString (timing.status)
                 + juce::String::fromUTF8 (" | 기준 출력 ") + (timing.referenceOutputIndex >= 0
                                                   ? juce::String (timing.referenceOutputIndex + 1)
                                                   : juce::String (juce::String::fromUTF8 ("사용 불가")))
                 + (timing.status == measurements::AcousticTimingStatus::referenceAligned
                        ? juce::String (juce::String::fromUTF8 (" | 직접음 도달 시간 / 거리 미상 (기준 정렬 IR)"))
                        : juce::String::fromUTF8 (" | 피크 상대 지연 ") + juce::String (timing.relativeDelayMs, 3) + " ms")
                 + " | SNR " + juce::String (timing.snrDb, 1) + " dB"
                 + juce::String::fromUTF8 (" | 신뢰도 ") + juce::String (timing.confidence * 100.0, 0) + "%";
            if (const auto relativeDistance =
                    measurements::estimateSignedRelativeAcousticDistanceMetres (timing))
                text += juce::String::fromUTF8 (" | 환산 경로 차이 ") + juce::String (*relativeDistance, 3) + " m";
            const auto referenceDistance = measurementPreferences.timingReferenceDistancesMetres.find (
                timing.referenceOutputIndex);
            if (referenceDistance != measurementPreferences.timingReferenceDistancesMetres.end())
            {
                if (const auto targetDistance =
                        measurements::estimateTargetAcousticDistanceMetres (
                            timing, timing.referenceOutputIndex, referenceDistance->second))
                    text += juce::String::fromUTF8 (" | 지연 환산 거리 ") + juce::String (*targetDistance, 3) + " m";
            }
            if (timing.clockDriftAvailable)
                text += juce::String::fromUTF8 (" | 클록 변동 ") + juce::String (timing.clockDriftPpm, 1) + " ppm";
            if (capture.pass.sweepRangeHz)
                text += juce::String::fromUTF8 (" | 스윕 ") + juce::String ((*capture.pass.sweepRangeHz)[0], 0) + "~"
                     + juce::String ((*capture.pass.sweepRangeHz)[1], 0) + " Hz";
            if (timing.message.isNotEmpty())
                text += " | " + timing.message;
            text += "\n";
            text += "\n";
        }
        if (! timingFailures.empty())
        {
            text += juce::String::fromUTF8 ("시간 측정 안내:\n");
            for (const auto& failure : timingFailures)
                text += "  " + failure + "\n";
            text += "\n";
        }
        if (! unresolvedTimingOutputs.empty())
        {
            text += juce::String::fromUTF8 ("시간을 다시 측정해야 하는 출력:");
            for (const auto output : unresolvedTimingOutputs)
                text += " " + juce::String (output + 1);
            text += "\n\n";
        }
    }
    if (captureActive)
        text = juce::String::fromUTF8 ("측정 중입니다.\n\n") + text;
    else if (levelCheckActive)
        text = juce::String::fromUTF8 ("레벨 확인 중입니다.\n\n") + text;
    if (verificationStatus.isNotEmpty()) text += "\n\n" + verificationStatus;
    summaryLabel.setText (text, juce::dontSendNotification);
    const auto actionActive = captureActive || levelCheckActive || sharedSessionBusy || selectedExportInFlight;
    clearCaptureButton.setEnabled (selectedRecord() != nullptr && ! actionActive);
    impulseWindowButton.setEnabled (selectedRecord() != nullptr && ! actionActive);
    capturedChannelBox.setEnabled (! captures.empty() && ! actionActive);
    updateResultControls();
    updateMicrophoneCalibrationControls();
    updateWorkflowHeader();
}

void OmnidirectionalMeasurementComponent::updatePreview()
{
    validateInlineFeatureEditor();
    static const std::array<juce::Colour, 8> colours {
        juce::Colour (0xff1f5f86), juce::Colour (0xff57a6cf), juce::Colour (0xffa83c35), juce::Colour (0xffdf8178),
        juce::Colour (0xff367c66), juce::Colour (0xffc47b32), juce::Colour (0xff70558f), juce::Colour (0xff58656e)
    };
    std::vector<measurement_ui::MeasurementPlotSeries> series;
    series.reserve (captures.size());
    const auto calibration =
        std::make_shared<const measurements::MicrophoneCalibrationState> (
            roomCorrectionWorkspace->microphoneCalibration());
    const auto applyFr = calibration->applyFrequencyResponse;
    auto sampleRate = 0.0;
    if (selectedPlotPathId.isEmpty() && ! captures.empty())
    {
        selectedPlotPathId = measurements::measurementPathStableId (
            { { measurements::MeasurementTargetDomain::hardwareOutput,
                captures.front().routingOutputIndex },
              measurements::MeasurementReceiverRole::omnidirectionalMicrophone });
    }
    for (size_t index = 0; index < captures.size(); ++index)
    {
        const auto& capture = captures[index];
        const auto key = measurements::MeasurementPathKey {
            { measurements::MeasurementTargetDomain::hardwareOutput,
              capture.routingOutputIndex },
            measurements::MeasurementReceiverRole::omnidirectionalMicrophone
        };
        if (const auto* path = resultSet().findPath (key))
        {
            auto built = measurement_ui::buildMeasurementPathPlotSeries (
                *path,
                { outputDisplayLabel (
                      capture.routingOutputIndex, capture.outputRole, capture.topologyStale),
                  colours[index % colours.size()],
                  measurements::measurementPathStableId (key) == selectedPlotPathId,
                  false });
            built.series.microphoneCalibration = calibration;
            built.series.applyMicrophoneFrequencyResponse = applyFr;
            built.series.followOutputGain = audioEngine.isProcessorIntegrated();
            built.series.outputGainDb = juce::isPositiveAndBelow (capture.routingOutputIndex, (int) outputPreviewGainsDb.size())
                ? outputPreviewGainsDb[(size_t) capture.routingOutputIndex] : 0.0;
            series.push_back (std::move (built.series));
        }
        if (sampleRate <= 0.0)
            sampleRate = capture.pass.sampleRate;
    }
    if (const auto& verification = roomCorrectionWorkspace->verificationSnapshot(); verification.has_value())
        for (const auto& path : verification->measurements.pathsInDisplayOrder())
        {
            auto built = measurement_ui::buildMeasurementPathPlotSeries (
                path, { path.stableLabel + (path.verificationLimited ? " (limited)" : ""),
                        juce::Colour (0xff70558f), false, false });
            built.series.stableId = "verification:" + juce::String (path.verificationAppliedRevision) + ":" + path.capturedUtc;
            built.series.microphoneCalibration = std::make_shared<const measurements::MicrophoneCalibrationState> (
                verification->microphoneCalibration);
            built.series.applyMicrophoneFrequencyResponse = verification->microphoneCalibration.applyFrequencyResponse;
            series.push_back (std::move (built.series));
            if (sampleRate <= 0.0) sampleRate = path.sampleRate;
        }
    measurement_ui::MeasurementResultPlotPresentation presentation;
    presentation.requestedFrequencyRangeHz = {
        sweepStartSlider.getValue(),
        juce::jmax (sweepStartSlider.getValue() + 1.0,
                    juce::jmin (sweepEndSlider.getValue(),
                                measurements::maximumMeasurementEndHz (sampleRate)))
    };
    presentation.sharedGainLinear = calculateAnalysisPreviewGain (
        captures,
        [] (const CaptureRecord& capture) -> const std::vector<float>&
        {
            return capture.pass.finalResponses[0];
        });
    previewPlot->setPlotInput (std::move (series), sampleRate, presentation);
    previewPlot->setMode (
        measurement_ui::MeasurementResultPlotComponent::modeFromComboId (
            previewModeBox.getSelectedId()));
    previewPlot->setMagnitudeSmoothing (smoothingModeFromComboId (smoothingBox.getSelectedId()));
    lastPreviewWorkspacePlotRevision = roomCorrectionWorkspace->plotRevision();
}


void OmnidirectionalMeasurementComponent::captureInlineEditorContext()
{
    ++inlineEditorRevision;
    inlineSourceGeneration = captureGeneration;
    inlineCapturedChannelId = capturedChannelBox.getSelectedId();
    inlineSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    inlineSelectedPath = selectedPlotPathId;
    inlineWorkspaceRevision = roomCorrectionWorkspace->changeRevision();
}

bool OmnidirectionalMeasurementComponent::inlineEditorContextIsCurrent() const
{
    return ! (isActionActive() || sharedSessionBusy || ! captureConfigurationEnabled) && ! audioEngine.isMeasurementWorkflowBusy()
        && inlineSourceGeneration == captureGeneration
        && inlineCapturedChannelId == capturedChannelBox.getSelectedId()
        && inlineSessionGeneration == audioEngine.getMeasurementSessionGeneration()
        && inlineSelectedPath == selectedPlotPathId && roomCorrectionWorkspace->changeRevision() == inlineWorkspaceRevision;
}

void OmnidirectionalMeasurementComponent::invalidateInlineFeatureEditor()
{
    if (! inlineFeatureHost.active()) return;
    ++inlineEditorRevision;
    inlineFeatureHost.invalidateSoon();
}

void OmnidirectionalMeasurementComponent::validateInlineFeatureEditor()
{
    if (inlineFeatureHost.active() && ! inlineEditorContextIsCurrent())
        invalidateInlineFeatureEditor();
}

void OmnidirectionalMeasurementComponent::openChannelLevels()
{
    if (isActionActive() || sharedSessionBusy || ! captureConfigurationEnabled || audioEngine.isMeasurementWorkflowBusy() || inlineFeatureHost.active()) return;
    captureInlineEditorContext();
    inlineFeatureHost.push (std::make_unique<MeasurementChannelLevels> (audioEngine),
                            juce::String::fromUTF8 ("측정 채널 레벨"));
}

void OmnidirectionalMeasurementComponent::openImpulseWindowSettings()
{
    if (isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy())
    {
        summaryLabel.setText (juce::String::fromUTF8 ("측정 중에는 IR 구간을 바꿀 수 없습니다."),
                              juce::dontSendNotification);
        return;
    }

    if (inlineFeatureHost.active())
    {
        inlineFeatureHost.toFront (false);
        return;
    }

    auto* record = selectedRecord();
    if (record == nullptr)
        return;

    if (record->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned)
    {
        summaryLabel.setText (juce::String::fromUTF8 ("이 LFE 응답은 기준 시간축을 사용합니다. 직접음 도달 시간을 모르므로 직접음 구간 제한 없이 저장된 IR을 사용합니다."), juce::dontSendNotification);
        return;
    }

    const auto key = measurements::MeasurementPathKey {
        { measurements::MeasurementTargetDomain::hardwareOutput, record->routingOutputIndex },
        measurements::MeasurementReceiverRole::omnidirectionalMicrophone
    };
    const auto* selectedPath = resultSet().findPath (key);
    const auto directPeak = selectedPath != nullptr
        ? selectedPath->validatedDirectPeakSample
        : juce::jlimit (0,
                       juce::jmax (0, (int) record->pass.finalResponses[0].size() - 1),
                       record->pass.directPeakSample - record->pass.cropStartSample);
    const auto irStart = measurements::findRewStyleIrStart (
        record->pass.finalResponses[0], directPeak, record->pass.sampleRate);
    const auto routingOutput = record->routingOutputIndex;
    const auto dialogGeneration = captureGeneration;
    const auto dialogSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    captureInlineEditorContext();
    const auto editorRevision = inlineEditorRevision;
    auto content = std::make_unique<measurement_ui::ImpulseWindowSettingsComponent> (
        record->impulseWindow,
        record->pass.sampleRate,
        (int) record->pass.finalResponses[0].size(),
        irStart.reliable ? irStart.sample : -1,
        directPeak,
        [safeThis = juce::Component::SafePointer<OmnidirectionalMeasurementComponent> (this),
         routingOutput,
         dialogGeneration,
         dialogSessionGeneration, editorRevision] (measurements::ImpulseWindowSettings settings, bool applyToAll)
        {
            if (safeThis == nullptr)
                return;
            safeThis->validateInlineFeatureEditor();
            if (safeThis->inlineEditorRevision != editorRevision
                || ! safeThis->inlineFeatureHost.active() || ! safeThis->inlineFeatureHost.isEnabled()
                || ! safeThis->inlineEditorContextIsCurrent())
                return;
            if (safeThis->isActionActive()
                || safeThis->sharedSessionBusy
                || safeThis->audioEngine.isMeasurementWorkflowBusy()
                || safeThis->captureGeneration != dialogGeneration
                || safeThis->audioEngine.getMeasurementSessionGeneration() != dialogSessionGeneration)
            {
                safeThis->summaryLabel.setText (
                    juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 IR 구간을 바꾸지 않았습니다."),
                    juce::dontSendNotification);
                return;
            }
            for (auto& capture : safeThis->captures)
            {
                if (! applyToAll && capture.routingOutputIndex != routingOutput)
                    continue;
                capture.impulseWindow = capture.acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned
                    ? measurements::ImpulseWindowSettings {} : settings;
                safeThis->updateResultTarget (capture);
            }
            // This editor's explicit Apply legitimately advances the workspace.
            safeThis->inlineWorkspaceRevision = safeThis->roomCorrectionWorkspace->changeRevision();
            safeThis->updatePreview();
            safeThis->updateSummary();
        });

    content->setSize (650, 380);
    inlineFeatureHost.push (std::move (content), juce::String::fromUTF8 ("IR 구간"));
}

void OmnidirectionalMeasurementComponent::clearSelectedCapture()
{
    if (selectedExportInFlight) return;
    const auto index = capturedChannelBox.getSelectedId() - 2;
    if (! juce::isPositiveAndBelow (index, (int) captures.size())) return;
    const auto output = captures[(size_t) index].routingOutputIndex;
    ++captureGeneration;
    roomCorrectionWorkspace->clearTarget ({
        measurements::MeasurementTargetDomain::hardwareOutput, output });
    captures.erase (captures.begin() + index);
    measurements::setOmnidirectionalTimingUnresolved (unresolvedTimingOutputs, output, false);
    const auto failurePrefix = juce::String::fromUTF8("출력 ") + juce::String (output + 1) + ":";
    timingFailures.erase (std::remove_if (timingFailures.begin(),
                                         timingFailures.end(),
                                         [&failurePrefix] (const auto& failure)
                                         {
                                             return failure.startsWith (failurePrefix);
                                         }),
                          timingFailures.end());
    rebuildCapturedChannelChoices();
    updateSummary();
    updatePreview();
}

bool OmnidirectionalMeasurementComponent::canExportSelectedPaths() const
{
    return ! isActionActive() && ! sharedSessionBusy && captureConfigurationEnabled
        && ! audioEngine.isMeasurementWorkflowBusy() && resultSet().hasSelectedPaths();
}

// Shows the outcome here and passes it on to the page that asked for the export.
void OmnidirectionalMeasurementComponent::finishExport (bool succeeded, const juce::String& message, const juce::File& folder)
{
    if (message.isNotEmpty())
        summaryLabel.setText (message, juce::dontSendNotification);
    if (const auto report = std::exchange (exportReport, {}))
        report (succeeded, message, folder);
}

void OmnidirectionalMeasurementComponent::exportSelectedPaths (ExportReport report)
{
    finishExport (false, {}); // A newer request replaces one whose dialog is still open.
    exportReport = std::move (report);
    exportSelectedCaptureSet();
}

void OmnidirectionalMeasurementComponent::exportSelectedCaptureSet()
{
    if (isActionActive() || sharedSessionBusy || audioEngine.isMeasurementWorkflowBusy())
    {
        finishExport (false, juce::String::fromUTF8 ("측정 중에는 경로를 내보낼 수 없습니다."));
        return;
    }

    if (! resultSet().hasSelectedPaths())
    {
        finishExport (false, juce::String::fromUTF8 ("내보낼 측정 출력을 하나 이상 선택하세요."));
        return;
    }

    const auto initialFile = appStateStore.getSharedOrirDirectory().getChildFile (
        "orir-selected-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S") + ".wav");
    const auto snapshot = std::make_shared<measurements::MeasurementResultSet> (resultSet());
    const auto exportGeneration = captureGeneration;
    const auto exportSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    const auto timingReferenceForExport = commonStoredTimingReference (*snapshot);
    const auto preferences = appStateStore.loadMeasurementPreferences();
    const auto referenceDistance = preferences.timingReferenceDistancesMetres.find (
        timingReferenceForExport);
    const measurements::MeasurementSetExportMetadata exportMetadata {
        timingReferenceForExport,
        referenceDistance != preferences.timingReferenceDistancesMetres.end()
            ? std::optional<double> { referenceDistance->second } : std::nullopt
    };
    exportChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8 ("측정 내보내기 (WAV + JSON 메타데이터)"), initialFile, "*.wav");
    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> safeThis (this);
    exportChooser->launchAsync (juce::FileBrowserComponent::saveMode
                                    | juce::FileBrowserComponent::canSelectFiles
                                    | juce::FileBrowserComponent::warnAboutOverwriting,
                                [safeThis,
                                 snapshot,
                                 exportMetadata,
                                 exportGeneration,
                                 exportSessionGeneration] (const juce::FileChooser& chooser)
                                {
                                    if (safeThis == nullptr)
                                        return;
                                    if (chooser.getResult() == juce::File())
                                    {
                                        safeThis->finishExport (false, {});
                                        return;
                                    }
                                    if (safeThis->isActionActive()
                                        || safeThis->sharedSessionBusy
                                        || safeThis->audioEngine.isMeasurementWorkflowBusy()
                                        || safeThis->captureGeneration != exportGeneration
                                        || safeThis->audioEngine.getMeasurementSessionGeneration() != exportSessionGeneration)
                                    {
                                        safeThis->finishExport (false, juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 선택한 경로를 내보내지 않았습니다."));
                                        return;
                                    }

                                    safeThis->startSelectedCaptureExport (snapshot, chooser.getResult(), exportMetadata);
                                });
}

bool OmnidirectionalMeasurementComponent::startSelectedCaptureExport (
    std::shared_ptr<const measurements::MeasurementResultSet> snapshot,
    const juce::File& target,
    measurements::MeasurementSetExportMetadata metadata)
{
    if (selectedExportInFlight) return false;
    if (isActionActive() || sharedSessionBusy || ! captureConfigurationEnabled
        || audioEngine.isMeasurementWorkflowBusy() || ! snapshot
        || ! snapshot->hasSelectedPaths() || target == juce::File())
    {
        finishExport (false, juce::String::fromUTF8 ("측정이 진행 중이거나 사용할 수 없으면 선택한 경로를 저장할 수 없습니다. 기존 응답은 유지됩니다."));
        return false;
    }
    auto lease = std::make_shared<int> (0);
    if (! audioEngine.beginMeasurementWorkflow (lease.get()))
    {
        finishExport (false, juce::String::fromUTF8 ("다른 작업이 측정 세션을 사용 중입니다. 완료한 뒤 저장하세요."));
        return false;
    }
    selectedExportLease = lease;
    selectedExportInFlight = true;
    const auto operation = ++selectedExportOperation;
    const auto sourceGeneration = captureGeneration;
    // Workflow acquisition advances this generation. Save the post-acquire value.
    const auto sessionGeneration = audioEngine.getMeasurementSessionGeneration();
    const auto workspaceRevision = roomCorrectionWorkspace->changeRevision();
    summaryLabel.setText (juce::String::fromUTF8 ("선택한 측정 WAV와 해당 JSON 메타데이터를 저장하는 중..."), juce::dontSendNotification);
    updateCaptureConfigurationControls();
    juce::Component::SafePointer<OmnidirectionalMeasurementComponent> owner (this);
    selectedExportPool.addJob (new measurement_ui::MeasurementExportJob (
        std::move (snapshot), target, std::move (metadata),
        [owner, operation, sourceGeneration, sessionGeneration, workspaceRevision, lease]
        (measurement_ui::MeasurementExportResult result)
        {
            if (owner == nullptr || owner->selectedExportOperation != operation
                || owner->selectedExportLease != lease)
                return;
            const auto current = owner->captureGeneration == sourceGeneration
                && owner->audioEngine.getMeasurementSessionGeneration() == sessionGeneration
                && owner->roomCorrectionWorkspace->changeRevision() == workspaceRevision
                && owner->captureConfigurationEnabled
                && owner->audioEngine.isMeasurementWorkflowOwnedBy (lease.get());
            // Exact per-export ownership prevents releasing a foreign or newer
            // page workflow, even when its session generation has changed.
            owner->audioEngine.endMeasurementWorkflow (lease.get());
            owner->selectedExportLease.reset();
            owner->selectedExportInFlight = false;
            owner->updateCaptureConfigurationControls();
            const auto message = result.succeeded
                ? juce::String (juce::String::fromUTF8 ("측정 WAV와 해당 JSON 메타데이터를 내보냈습니다. 전체 보정 작업 공간을 유지하려면 프로젝트를 저장하세요."))
                : juce::String::fromUTF8 ("선택 항목 내보내기 실패: ") + result.error;
            const auto folder = result.succeeded ? result.target.getParentDirectory() : juce::File();
            if (current)
                owner->finishExport (result.succeeded, message, folder);
            else if (const auto report = std::exchange (owner->exportReport, {}))
                report (result.succeeded, message, folder); // The status line belongs to newer work.
        }), true);
    return true;
}

} // namespace xtc
