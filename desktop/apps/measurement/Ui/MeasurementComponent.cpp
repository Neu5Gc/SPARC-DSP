#include "Common/MeasurementMicrophoneSelector.h"
#include "Persistence/UxLabProfile.h"
#include "Common/MeasurementChannelLevels.h"
#include "MeasurementComponent.h"
#include "../Audio/BinauralClockRecovery.h"
#include "Common/MeasurementCaptureQuality.h"

#include "OmnidirectionalMeasurementComponent.h"
#include "Common/MeasurementPageLayout.h"
#include "AppIdentity.h"
#include "Audio/SharedDeviceInputPolicy.h"
#include "Brir/BrirItdAlignment.h"
#include "Brir/BrirPreviewPlotUtils.h"
#include "Brir/BrirSanityCheck.h"
#include "../../processor/HeadTracking/HeadTrackingService.h"
#include "Common/ImpulseWindowSettingsComponent.h"
#include "Common/MeasurementResultPlotModel.h"
#include "Measurements/MeasurementSetExporter.h"
#include "UiTheme.h"
#include "Xtc/Evaluation/FractionalOctaveSmoothing.h"

#include <cmath>
#include <limits>
#include <numeric>
#include <utility>

namespace xtc
{
namespace
{
constexpr int measurementResultHeight = 540;
constexpr int measurementSectionGap = 16;
constexpr int measurementCardMinimumWidth = 600;
constexpr float micCalibrationExtraPlaybackAttenuationDb = -18.0f;
constexpr float meterMinimumDb = -90.0f;
constexpr double headPoseStabilitySeconds = 0.5;
constexpr double headPoseStabilityRotationDegrees = 2.0;
constexpr double maximumAnchorRotationFromCenterDegrees = 5.0;
constexpr size_t liveMonitorBlockReserveSamples = 16384;
const auto stopActionColour = juce::Colour (0xffa83c35);

struct HeadTrackedCaptureTarget
{
    const char* id;
    double canonicalLateralPosition;
    HeadTrackedBrirAnchorRole role;
};

// Keep storage in spatial order while first measuring centre and the left
// extreme. The latter calibrates the raw lateral span for every later target.
constexpr std::array<HeadTrackedCaptureTarget, 9> headTrackedTargets {{
    { "L100", -1.00, HeadTrackedBrirAnchorRole::production },
    { "L75",  -0.75, HeadTrackedBrirAnchorRole::validation },
    { "L50",  -0.50, HeadTrackedBrirAnchorRole::production },
    { "L25",  -0.25, HeadTrackedBrirAnchorRole::validation },
    { "C",     0.00, HeadTrackedBrirAnchorRole::production },
    { "R25",   0.25, HeadTrackedBrirAnchorRole::validation },
    { "R50",   0.50, HeadTrackedBrirAnchorRole::production },
    { "R75",   0.75, HeadTrackedBrirAnchorRole::validation },
    { "R100",  1.00, HeadTrackedBrirAnchorRole::production }
}};

constexpr size_t headTrackedLeftTargetIndex = 0;
constexpr size_t headTrackedCentreTargetIndex = 4;
constexpr size_t headTrackedRightTargetIndex = 8;
constexpr std::array<size_t, 9> headTrackedCaptureOrder {{
    headTrackedCentreTargetIndex,
    headTrackedLeftTargetIndex,
    1, 2, 3, 5, 6, 7,
    headTrackedRightTargetIndex
}};
constexpr double headTrackedCanonicalTargetTolerance = 0.25 * 0.15;

constexpr bool hasValidHeadTrackedCapturePlan() noexcept
{
    std::array<bool, headTrackedTargets.size()> seen {};
    for (const auto index : headTrackedCaptureOrder)
    {
        if (index >= headTrackedTargets.size() || seen[index])
            return false;
        seen[index] = true;
    }
    for (size_t index = 1; index < headTrackedTargets.size(); ++index)
        if (headTrackedTargets[index - 1].canonicalLateralPosition
                >= headTrackedTargets[index].canonicalLateralPosition)
            return false;
    return headTrackedTargets[headTrackedLeftTargetIndex].canonicalLateralPosition == -1.0
        && headTrackedTargets[headTrackedCentreTargetIndex].canonicalLateralPosition == 0.0
        && headTrackedTargets[headTrackedRightTargetIndex].canonicalLateralPosition == 1.0
        && headTrackedTargets[headTrackedLeftTargetIndex].role
               == HeadTrackedBrirAnchorRole::production
        && headTrackedTargets[headTrackedCentreTargetIndex].role
               == HeadTrackedBrirAnchorRole::production
        && headTrackedTargets[headTrackedRightTargetIndex].role
               == HeadTrackedBrirAnchorRole::production;
}

static_assert (hasValidHeadTrackedCapturePlan(),
               "Head Tracking targets must be spatially ordered and captured centre-first with unique indices.");

juce::String describeHeadTrackedTarget (const HeadTrackedCaptureTarget& target)
{
    if (target.canonicalLateralPosition == 0.0)
        return juce::String::fromUTF8 ("중앙");
    const auto side = target.canonicalLateralPosition < 0.0
        ? juce::String (juce::String::fromUTF8 ("왼쪽 "))
        : juce::String (juce::String::fromUTF8 ("오른쪽 "));
    return side
         + juce::String ((int) std::round (
               std::abs (target.canonicalLateralPosition) * 100.0))
         + "%";
}

void setActionButtonState (juce::TextButton& button,
                           const juce::String& idleText,
                           bool isStopAction,
                           bool enabled)
{
    const auto text = isStopAction ? juce::String (juce::String::fromUTF8("중지")) : idleText;
    const auto colour = isStopAction ? stopActionColour : ui::accentColour();
    if (button.getButtonText() != text)
        button.setButtonText (text);
    if (button.findColour (juce::TextButton::buttonColourId) != colour)
        button.setColour (juce::TextButton::buttonColourId, colour);
    if (button.isEnabled() != enabled)
        button.setEnabled (enabled);
}

float peakAbsOf (const std::vector<float>& samples)
{
    auto peak = 0.0f;
    for (const auto sample : samples)
        if (std::isfinite (sample))
            peak = juce::jmax (peak, std::abs (sample));
    return peak;
}

double rmsOf (const std::vector<float>& samples)
{
    if (samples.empty())
        return 0.0;

    double sum = 0.0;
    int count = 0;
    for (const auto sample : samples)
    {
        if (! std::isfinite (sample))
            continue;
        sum += (double) sample * (double) sample;
        ++count;
    }

    return count > 0 ? std::sqrt (sum / (double) count) : 0.0;
}

float toDbFs (float linear)
{
    return linear > 0.0f ? juce::Decibels::gainToDecibels (linear, meterMinimumDb) : meterMinimumDb;
}

juce::String fmtDb (double linear)
{
    return juce::String (juce::Decibels::gainToDecibels ((float) linear, -180.0f), 1) + " dBFS";
}

juce::File normaliseWavExportTarget (const juce::File& chosenFile)
{
    if (chosenFile == juce::File())
        return {};

    auto target = chosenFile;
    if (! target.hasFileExtension (".wav"))
        target = target.getSiblingFile (target.getFileNameWithoutExtension() + ".wav");

    return target;
}

juce::File normaliseHeadTrackedBrirExportTarget (const juce::File& chosenFile)
{
    if (chosenFile == juce::File())
        return {};
    return chosenFile.hasFileExtension (".sparcbrir") ? chosenFile
        : chosenFile.getSiblingFile (chosenFile.getFileNameWithoutExtension() + ".sparcbrir");
}

bool isSameFilePath (const juce::File& left, const juce::File& right)
{
    if (left == juce::File() || right == juce::File())
        return false;

    return left.getFullPathName().equalsIgnoreCase (right.getFullPathName());
}

juce::File buildTimestampedBrirFile (const juce::File& directory)
{
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    return directory.getChildFile ("brir-" + stamp + ".wav");
}

juce::File buildTimestampedHeadTrackedBrirFile (const juce::File& directory)
{
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    return directory.getChildFile ("head-tracked-brir-" + stamp + ".sparcbrir");
}

double wrapYawDegrees (double degrees) noexcept
{
    auto wrapped = std::fmod (degrees + 180.0, 360.0);
    if (wrapped < 0.0)
        wrapped += 360.0;
    return wrapped - 180.0;
}

double lateralHoldTolerance (head_tracking::LateralCoordinateSpace space) noexcept
{
    return space == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
        ? 1.0 : 0.01;
}

double minimumHeadTrackedSpan (head_tracking::LateralCoordinateSpace space) noexcept
{
    return space == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
        ? 2.0 : 0.02;
}

double maximumHeadTrackedSpan (head_tracking::LateralCoordinateSpace space) noexcept
{
    return space == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
        ? 200.0 : 1.0;
}

bool rotationIsNear (const head_tracking::Pose6D& first,
                     const head_tracking::Pose6D& second,
                     double toleranceDegrees) noexcept
{
    return std::abs (wrapYawDegrees (first.yawDegrees - second.yawDegrees)) <= toleranceDegrees
        && std::abs (wrapYawDegrees (first.pitchDegrees - second.pitchDegrees)) <= toleranceDegrees
        && std::abs (wrapYawDegrees (first.rollDegrees - second.rollDegrees)) <= toleranceDegrees;
}

juce::File buildTimestampedMicCalibrationFile (const juce::File& directory)
{
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    return directory.getChildFile ("mic-calibration-" + stamp + ".wav");
}

juce::String describeMicCalibrationCompensation (const xtc::MicCalibrationCompensation& compensation)
{
    if (! compensation.valid)
        return "Binaural L/R correction loaded, but no valid compensation could be derived.";

    return "Binaural L/R correction compensation | L "
         + juce::String (juce::Decibels::gainToDecibels (compensation.gainLinear[0], -180.0f), 1) + " dB"
         + " | R "
         + juce::String (juce::Decibels::gainToDecibels (compensation.gainLinear[1], -180.0f), 1) + " dB"
         + " | shift L " + juce::String (compensation.sampleShift[0]) + " samples"
         + " | shift R " + juce::String (compensation.sampleShift[1]) + " samples";
}

juce::String eventSpeakerLabel (int outputChannel)
{
    if (outputChannel == 0)
        return "left";
    if (outputChannel == 1)
        return "right";
    return "none";
}

juce::String objectString (const juce::DynamicObject* object, const char* key)
{
    if (object == nullptr)
        return {};

    const auto value = object->getProperty (key);
    return value.isVoid() ? juce::String() : value.toString();
}

bool objectBool (const juce::DynamicObject* object, const char* key, bool fallback)
{
    if (object == nullptr)
        return fallback;

    const auto value = object->getProperty (key);
    return value.isVoid() ? fallback : (bool) value;
}

double objectDouble (const juce::DynamicObject* object, const char* key, double fallback)
{
    if (object == nullptr)
        return fallback;

    const auto value = object->getProperty (key);
    return value.isVoid() ? fallback : (double) value;
}

struct StrongPrePeakDiagnostic
{
    bool detected = false;
    int mainPeakSample = 0;
    int prePeakSample = 0;
    float mainPeakAbs = 0.0f;
    float prePeakAbs = 0.0f;
};

StrongPrePeakDiagnostic findStrongPrePeak (const std::vector<float>& samples,
                                           int minimumLeadSamples,
                                           float relativeThresholdLinear)
{
    StrongPrePeakDiagnostic result;

    for (int index = 0; index < (int) samples.size(); ++index)
    {
        const auto magnitude = std::abs (samples[(size_t) index]);
        if (std::isfinite (magnitude) && magnitude > result.mainPeakAbs)
        {
            result.mainPeakAbs = magnitude;
            result.mainPeakSample = index;
        }
    }

    const auto searchEnd = result.mainPeakSample - minimumLeadSamples;
    if (result.mainPeakAbs <= 0.0f || searchEnd <= 0)
        return result;

    for (int index = 0; index <= searchEnd; ++index)
    {
        const auto magnitude = std::abs (samples[(size_t) index]);
        if (std::isfinite (magnitude) && magnitude > result.prePeakAbs)
        {
            result.prePeakAbs = magnitude;
            result.prePeakSample = index;
        }
    }

    result.detected = result.prePeakAbs >= result.mainPeakAbs * relativeThresholdLinear;
    return result;
}

}

class MeasurementComponent::MeasurementPassAnalysisJob final : public juce::ThreadPoolJob
{
public:
    MeasurementPassAnalysisJob (
        juce::Component::SafePointer<MeasurementComponent> ownerToNotify,
        int generationToNotify,
        CaptureWorkflow workflowToUse,
        MeasurementCaptureResult captureToAnalyse,
        BrirMeasurementProcessor::PreparedSweep preparedSweepToUse,
        BrirMeasurementProcessor::ProcessingOptions processingOptionsToUse,
        measurements::AcousticTimingSequence independentTimingToUse)
        : juce::ThreadPoolJob ("binaural-measurement-pass-analysis"),
          owner (std::move (ownerToNotify)),
          generation (generationToNotify),
          workflow (workflowToUse),
          capture (std::move (captureToAnalyse)),
          preparedSweep (std::move (preparedSweepToUse)),
          processingOptions (processingOptionsToUse),
          independentTiming (std::move (independentTimingToUse))
    {
    }

    JobStatus runJob() override
    {
        if (shouldExit())
            return jobHasFinished;

        MeasurementPassAnalysisResult result;
        result.outputChannel = capture.outputChannel;
        result.inputChannels = capture.inputChannels;
        const int ipsilateral=capture.outputChannel==0?0:1;
        if(capture.independentMicrophoneClock)
        {
            auto recovered=measurements::recoverIndependentBinauralSweep(capture.recordedInputs,ipsilateral,preparedSweep,independentTiming);
            if(!recovered)result.pass.error=recovered.error;
            else
            {
                processingOptions.excitationGainLinear=capture.excitationGainAt(independentTiming.schedule.targetStartSample);
                processingOptions.directPeakHintSample=recovered.timing.targetDirectPeakSample;
                result.pass=BrirMeasurementProcessor::processCapturedPass(recovered.targets,capture.sampleRate,ipsilateral,preparedSweep,processingOptions);
                if(recovered.timing.warning.isNotEmpty())result.pass.warnings.add(recovered.timing.warning);
                result.pass.warnings.add("Independent microphone clock recovered once for both ears: "+juce::String(recovered.timing.clockDriftPpm,3)+" ppm; physical interaural timing retained.");
            }
        }
        else
        {
            processingOptions.excitationGainLinear=capture.excitationGainAt(0);
            result.pass=BrirMeasurementProcessor::processCapturedPass(capture.recordedInputs,capture.sampleRate,ipsilateral,preparedSweep,processingOptions);
        }

        if (shouldExit())
            return jobHasFinished;

        juce::MessageManager::callAsync ([owner = owner,
                                          generation = generation,
                                          workflow = workflow,
                                          result = std::move (result)]() mutable
        {
            if (owner != nullptr)
                owner->handleMeasurementAnalysisFinished (
                    std::move (result), workflow, generation);
        });
        return jobHasFinished;
    }

private:
    juce::Component::SafePointer<MeasurementComponent> owner;
    int generation = 0;
    CaptureWorkflow workflow = CaptureWorkflow::none;
    MeasurementCaptureResult capture;
    BrirMeasurementProcessor::PreparedSweep preparedSweep;
    BrirMeasurementProcessor::ProcessingOptions processingOptions;
    measurements::AcousticTimingSequence independentTiming;
};

class HeadTrackedBundleExportJob final : public juce::ThreadPoolJob
{
public:
    HeadTrackedBundleExportJob (juce::Component::SafePointer<MeasurementComponent> ownerToNotify,
                                std::shared_ptr<const HeadTrackedBrirBundle> bundleToSave,
                                juce::File destinationToUse,
                                juce::File cacheToUse,
                                bool handoffIsAllowed,
                                int generationToNotify)
        : juce::ThreadPoolJob ("head-tracked-brir-export"), owner (std::move (ownerToNotify)),
          bundle (std::move (bundleToSave)), destination (std::move (destinationToUse)),
          cache (std::move (cacheToUse)), handoffAllowed (handoffIsAllowed), generation (generationToNotify) {}

    JobStatus runJob() override
    {
        juce::String destinationError;
        const auto destinationSaved = bundle != nullptr && ! shouldExit()
            && HeadTrackedBrirBundleSerializer::save (
                destination, *bundle, destinationError);
        juce::String cacheError;
        const auto cacheRequired = handoffAllowed && destinationSaved
                                && ! isSameFilePath (destination, cache);
        auto cacheSaved = handoffAllowed && ! cacheRequired;
        if (cacheRequired && ! shouldExit())
            cacheSaved = HeadTrackedBrirBundleSerializer::save (
                cache, *bundle, cacheError);
        else if (cacheRequired)
            cacheError = juce::String::fromUTF8 ("공간 처리 자동 전달을 취소했습니다.");
        else if (! handoffAllowed)
            cacheError = juce::String::fromUTF8 ("9개 위치 BRIR 중 신뢰도 경고가 있어 공간 처리 자동 전달을 건너뛰었습니다.");

        juce::MessageManager::callAsync (
            [owner = owner, generation = generation, destinationSaved,
             cacheSaved, handoffAllowed = handoffAllowed, destinationError, cacheError]()
        {
            if (owner == nullptr)
                return;
            owner->headTrackedBundleExportInFlight = false;
            owner->releaseMeasurementWorkflow();
            owner->setDeviceConfigurationLocked (false);
            if (owner->measurementCallbackGeneration != generation)
            {
                owner->updateStatus (
                    destinationSaved
                        ? juce::String (
                              juce::String::fromUTF8 ("머리 추적 BRIR 번들을 내보냈지만 완료 전에 측정 상태가 바뀌었습니다. 자동 전달 상태는 현재 상태를 반영하지 않습니다."))
                        : juce::String (
                              juce::String::fromUTF8 ("측정 상태가 바뀐 뒤 머리 추적 BRIR 번들 내보내기가 끝났습니다.")));
                owner->appendLog (
                    "Head Tracking BRIR Bundle export completion belonged to an older measurement generation.");
                owner->updateResultSelectionControls();
                return;
            }
            if (destinationSaved && handoffAllowed && cacheSaved)
            {
                owner->updateStatus (juce::String::fromUTF8 ("BRIR 번들을 저장했습니다. XTC에서 불러올 수 있습니다.\n") +
                                     juce::String::fromUTF8 ("공간 처리에서 소스, 설계, 설치 상태를 확인하세요."));
                owner->appendLog ("Head Tracking BRIR Bundle export complete.");
            }
            else if (destinationSaved)
            {
                const auto detail = cacheError.isNotEmpty()
                    ? cacheError : juce::String (juce::String::fromUTF8 ("전달용 캐시를 갱신하지 못했습니다."));
                owner->updateStatus (
                    juce::String::fromUTF8 ("BRIR 번들을 저장했지만 XTC 캐시 갱신을 건너뛰었거나 실패했습니다.\n") +
                    juce::String::fromUTF8 ("공간 처리에서 저장한 번들을 불러와 품질을 확인하세요."));
                owner->statusLabel.setTooltip (owner->statusLabel.getText() + "\n" + detail);
                owner->appendLog (
                    "Head Tracking BRIR Bundle file exported; automatic handoff failed: "
                    + detail);
            }
            else
            {
                const auto message = destinationError.isNotEmpty()
                    ? destinationError
                    : juce::String (juce::String::fromUTF8 ("대상 파일을 쓸 수 없습니다."));
                owner->updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 번들 내보내기 실패: ") + message);
                owner->appendLog ("Head Tracking BRIR Bundle export failed: " + message);
            }
            owner->updateResultSelectionControls();
        });
        return jobHasFinished;
    }
private:
    juce::Component::SafePointer<MeasurementComponent> owner;
    std::shared_ptr<const HeadTrackedBrirBundle> bundle;
    juce::File destination, cache;
    bool handoffAllowed = false;
    int generation = 0;
};

namespace measurement_ui
{
namespace
{
struct MicrophoneListener
{
    virtual void microphoneChanged (MeasurementAudioEngine&) = 0;
};

juce::ListenerList<MicrophoneListener> microphoneListeners;
}

void notifyMicrophoneChanged (MeasurementAudioEngine& session)
{
    microphoneListeners.call ([&session] (MicrophoneListener& listener) { listener.microphoneChanged (session); });
}
}

class MeasurementComponent::MeasurementInputSelectorComponent final : public juce::Component,
                                                                     private measurement_ui::MicrophoneListener
{
public:
    MeasurementInputSelectorComponent (MeasurementAudioEngine& engineToUse,
                                       std::function<void()> changedCallback,
                                       std::function<bool()> blockedCallback)
        : engine (engineToUse), manager (engineToUse.getDeviceManager()), microphoneSelector (engineToUse), onChanged (std::move (changedCallback)), isBlocked (std::move (blockedCallback))
    {
        titleLabel.setText (juce::String::fromUTF8("측정 마이크 입력"), juce::dontSendNotification);
        titleLabel.setFont (juce::FontOptions (17.f, juce::Font::bold));
        channelsLabel.setText (juce::String::fromUTF8("사용할 마이크 채널"), juce::dontSendNotification);
        statusLabel.setJustificationType (juce::Justification::topLeft);
        statusLabel.setMinimumHorizontalScale (0.75f);

        for (auto* label : { &titleLabel, &channelsLabel, &statusLabel })
        {
            label->setColour (juce::Label::textColourId, ui::textColour());
            addAndMakeVisible (*label);
        }
        statusLabel.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.72f));
        addAndMakeVisible (microphoneSelector);
        microphoneSelector.isBlocked = [this] { return interactionBlocked(); };
        microphoneSelector.onChanged = [this] { measurement_ui::notifyMicrophoneChanged (engine); };
        leftInputLabel.setText (juce::String::fromUTF8 ("왼쪽 귀 (L)"), juce::dontSendNotification);
        rightInputLabel.setText (juce::String::fromUTF8 ("오른쪽 귀 (R)"), juce::dontSendNotification);
        for (auto* label : { &leftInputLabel, &rightInputLabel })
        {
            label->setColour (juce::Label::textColourId, ui::textColour());
            addAndMakeVisible (*label);
        }
        for (auto* box : { &leftInputBox, &rightInputBox })
        {
            addAndMakeVisible (*box);
            box->setTextWhenNothingSelected (juce::String::fromUTF8 ("물리 입력 선택"));
            box->setTextWhenNoChoicesAvailable (juce::String::fromUTF8 ("사용할 입력 없음"));
            box->setTooltip (juce::String::fromUTF8 ("마이크를 연결한 실제 장치 입력을 지정하세요. L과 R은 서로 다른 입력입니다."));
        }
        leftInputBox.setComponentID ("measurement-input-left");
        rightInputBox.setComponentID ("measurement-input-right");
        leftInputBox.setTitle (juce::String::fromUTF8 ("왼쪽 귀 (L) 물리 마이크 입력"));
        rightInputBox.setTitle (juce::String::fromUTF8 ("오른쪽 귀 (R) 물리 마이크 입력"));
        leftInputBox.onChange = [this] { applyEarSelection (0); };
        rightInputBox.onChange = [this] { applyEarSelection (1); };
        addAndMakeVisible (swapEarsButton);
        swapEarsButton.setComponentID ("measurement-swap-ear-inputs");
        swapEarsButton.setTooltip (juce::String::fromUTF8 ("좌우 귀 마이크 역할을 바꿉니다. 오디오 장치나 재생 채널은 바뀌지 않습니다."));
        ui::styleSecondaryButton (swapEarsButton);
        swapEarsButton.onClick = [this]
        {
            if (! swapEarsButton.isEnabled() || interactionBlocked()) return;
            earsSwapped = ! earsSwapped;
            updateStatus();
            if (onChanged != nullptr) onChanged();
        };
        refresh (true);
        measurement_ui::microphoneListeners.add (this);
    }

    ~MeasurementInputSelectorComponent() override
    {
        measurement_ui::microphoneListeners.remove (this);
    }

    void microphoneChanged (MeasurementAudioEngine& session) override
    {
        if (&session != &engine) return;
        selectedMicrophones.clear();
        earsSwapped = false;
        refresh();
        if (onChanged) onChanged();
    }

    bool refresh (bool scanDevices = false)
    {
        if (ux_lab::isReviewMode()) {statusLabel.setText(juce::String::fromUTF8(requiredChannelCount==1?"마이크를 연결한 뒤 입력 한 개를 선택하세요.":"양 귀 측정에는 서로 다른 마이크 입력 2개가 필요합니다. 모노 마이크는 무지향 측정에서 사용하세요."),juce::dontSendNotification);return false;}
        const juce::ScopedValueSetter<bool> scopedRefresh (refreshing, true);
        auto setup = manager.getAudioDeviceSetup();
        juce::StringArray inputChannelNames;
        juce::BigInteger activeInputChannels;
        inputChannelNames = engine.measurementInputNames();
        activeInputChannels = engine.measurementInputMask();

        juce::ignoreUnused (scanDevices);
        microphoneSelector.refresh();
        selectedMicrophones = audio_device::measurementSelection (selectedMicrophones, activeInputChannels, requiredChannelCount);
        channelsLabel.setText (requiredChannelCount == 1
            ? juce::String::fromUTF8("무지향 마이크 입력") : juce::String::fromUTF8("측정 마이크 채널"), juce::dontSendNotification);

        juce::String nextUiSignature;
        nextUiSignature << engine.measurementMicrophoneId() << "|" << setup.inputDeviceName << "|" << requiredChannelCount << "|"
                        << selectedMicrophones.toString (16) << "|"
                        << inputChannelNames.joinIntoString ("\n") << "|";
        for (auto channel = activeInputChannels.findNextSetBit (0);
             channel >= 0;
             channel = activeInputChannels.findNextSetBit (channel + 1))
            nextUiSignature << channel << ",";

        if (nextUiSignature == lastUiSignature)
        {
            updateStatus();
            return false;
        }

        lastUiSignature = std::move (nextUiSignature);
        rebuildChannelToggles();
        resized();
        repaint();
        updateStatus();
        return true;
    }

    juce::String getLastInputError() const { return lastError; }
    juce::String getLastInputRequest() const { return lastInputRequest; }
    juce::BigInteger getSelectedMicrophones() const
    {
        return selectedMicrophones;
    }

    std::array<int, 2> selectedEarInputs() const
    {
        const auto mask = getSelectedMicrophones();
        std::array<int, 2> pair { mask.findNextSetBit (0), -1 };
        if (pair[0] >= 0) pair[1] = mask.findNextSetBit (pair[0] + 1);
        if (earsSwapped) std::swap (pair[0], pair[1]);
        return pair;
    }

    int getPreferredHeight (int availableWidth) const noexcept
    {
        juce::ignoreUnused (availableWidth);
        return requiredChannelCount == 1 ? 258 : 408;
    }

    int microphoneHeight() const noexcept { return microphoneSelector.contentHeight(); }
    int channelTop() const noexcept { return 52 + microphoneSelector.contentHeight() + 14; }
    void useStudioLayout (std::function<void()> reflow)
    {
        studioLayout = true;
        microphoneSelector.onHeightChanged = [this, reflow = std::move (reflow)] { resized(); reflow(); };
    }

    void setRequiredChannelCount (int count)
    {
        requiredChannelCount = juce::jlimit (1, 2, count);
        if(ux_lab::isReviewMode())refresh();
        // A family/page activation selects a capture role count, not a new
        // device configuration. Preserve every enabled physical input; only
        // an explicit device or microphone-menu action may change its mask.
    }

    void paint (juce::Graphics& g) override
    {
        ui::paintCard (g, getLocalBounds());
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        titleLabel.setBounds (area.removeFromTop (28));
        area.removeFromTop (8);
        microphoneSelector.setBounds (area.removeFromTop (microphoneSelector.contentHeight()));
        area.removeFromTop (14);
        channelsLabel.setBounds (area.removeFromTop (24)); area.removeFromTop (4);
        const auto binaural = requiredChannelCount == 2;
        for (auto* component : { (juce::Component*) &leftInputLabel, (juce::Component*) &rightInputLabel,
                                 (juce::Component*) &leftInputBox, (juce::Component*) &rightInputBox })
            component->setVisible (binaural);
        if (binaural)
        {
            auto pair=area.removeFromTop(68);
            for(int role=0;role<2;++role)
            {
                auto channel=pair.removeFromLeft(pair.getWidth()/(2-role)).reduced(3,0);
                (role==0?leftInputLabel:rightInputLabel).setBounds(channel.removeFromTop(26));
                (role==0?leftInputBox:rightInputBox).setBounds(channel.removeFromTop(40));
            }
            area.removeFromTop(12);
        }
        auto footer = area;
        swapEarsButton.setVisible (requiredChannelCount == 2);
        if (requiredChannelCount == 2)
        {
            swapEarsButton.setBounds (footer.removeFromTop (40));
            footer.removeFromTop (8);
        }
        if(studioLayout && !binaural)footer.removeFromTop(104);
        statusLabel.setBounds (footer);
    }

private:
    bool interactionBlocked() const { return ! isEnabled() || (isBlocked != nullptr && isBlocked()); }

    void rebuildChannelToggles()
    {
        channelToggles.clear();
        leftInputBox.clear (juce::dontSendNotification);
        rightInputBox.clear (juce::dontSendNotification);
        // Omni capture already has its own physical-channel selector. Showing
        // another independent microphone choice here would be misleading.
        if (audio_device::usesAsio (manager) && requiredChannelCount == 1) return;
        const auto names = engine.measurementInputNames();
        const auto active = engine.measurementInputMask();
        auto channelCount = names.size();
        for (auto channel = active.findNextSetBit (0);
             channel >= 0;
             channel = active.findNextSetBit (channel + 1))
            channelCount = juce::jmax (channelCount, channel + 1);

        // Some Windows Audio endpoints expose active input bits but omit channel
        // names. The active mask is authoritative for measurement capture, so keep
        // those channels selectable and use deterministic fallback labels.
        for (int channel = 0; channel < channelCount; ++channel)
        {
            auto toggle = std::make_unique<juce::ToggleButton>();
            auto label = juce::String::fromUTF8 ("물리 입력 ") + juce::String (channel + 1);
            if (juce::isPositiveAndBelow (channel, names.size()) && names[channel].isNotEmpty())
                label += " - " + names[channel];
            toggle->setButtonText (label);
            toggle->setToggleState (selectedMicrophones[channel], juce::dontSendNotification);
            toggle->setEnabled (active[channel]);
            toggle->setComponentID ("measurement-microphone-" + juce::String (channel + 1));
            toggle->setColour (juce::ToggleButton::textColourId, ui::textColour());
            toggle->setColour (juce::ToggleButton::tickColourId, ui::darkTickColour());
            toggle->onClick = [this, channel] { applyChannelSelection (channel); };
            // The mask remains an internal device configuration detail. The
            // visible controls assign each physical input to an explicit ear.
            addChildComponent (*toggle);
            if (active[channel])
            {
                leftInputBox.addItem (label, channel + 1);
                rightInputBox.addItem (label, channel + 1);
            }
            channelToggles.push_back (std::move (toggle));
        }
    }

    void applyEarSelection (int role)
    {
        if (refreshing) return;
        if (interactionBlocked() || requiredChannelCount != 2) { updateStatus(); return; }
        const auto channel = (role == 0 ? leftInputBox : rightInputBox).getSelectedId() - 1;
        if (channel < 0) return;
        auto pair = selectedEarInputs();
        const auto previousSwapped = earsSwapped;
        if (channel == pair[(size_t) (1 - role)])
            std::swap (pair[0], pair[1]);
        else pair[(size_t) role] = channel;
        juce::BigInteger channels;
        for (auto input : pair) if (input >= 0) channels.setBit (input);
        earsSwapped = pair[0] > pair[1];
        applyChannelMask (channels);
        if (lastError.isNotEmpty())
        {
            earsSwapped = previousSwapped;
            updateStatus();
        }
    }

    void applyChannelSelection (int clickedChannel)
    {
        if (refreshing)
            return;

        juce::BigInteger channels;
        for (int channel = 0; channel < (int) channelToggles.size(); ++channel)
            channels.setBit (channel, channelToggles[(size_t) channel]->getToggleState());

        if (requiredChannelCount == 1)
        {
            channels.clear();
            channels.setBit (clickedChannel);
        }
        else
        {
            if (! channelToggles[(size_t) clickedChannel]->getToggleState())
                channels.setBit (clickedChannel);

            while (channels.countNumberOfSetBits() > requiredChannelCount)
            {
                const auto channel = channels.findNextSetBit (0);
                if (channel == clickedChannel)
                {
                    const auto next = channels.findNextSetBit (channel + 1);
                    if (next >= 0)
                        channels.clearBit (next);
                    else
                        break;
                }
                else
                    channels.clearBit (channel);
            }

            for (int channel = 0;
                 channel < (int) channelToggles.size() && channels.countNumberOfSetBits() < requiredChannelCount;
                 ++channel)
                if (channelToggles[(size_t) channel]->isEnabled()) channels.setBit (channel);
        }

        applyChannelMask (channels);
    }

    void applyChannelMask (const juce::BigInteger& channels)
    {
        if (interactionBlocked()) return;
        if (channels.countNumberOfSetBits() != requiredChannelCount)
        {
            lastError = juce::String::fromUTF8 ("선택한 입력 장치에 다음 채널 수가 없습니다: ")
                      + juce::String (requiredChannelCount) + juce::String::fromUTF8 ("개 (이 측정 모드에 필요).");
            refresh();
            return;
        }

        if ((channels & engine.measurementInputMask()) != channels)
            lastError = juce::String::fromUTF8 ("선택한 마이크에서 해당 입력을 사용할 수 없습니다.");
        else
        {
            selectedMicrophones = channels;
            lastError.clear();
            lastInputRequest = "Measurement roles: " + channels.toString (16);
        }
        refresh();
        if (onChanged) onChanged();
    }

    void updateStatus()
    {
        const auto selectedPair = selectedEarInputs();
        leftInputBox.setSelectedId (selectedPair[0] + 1, juce::dontSendNotification);
        rightInputBox.setSelectedId (selectedPair[1] + 1, juce::dontSendNotification);
        swapEarsButton.setEnabled (requiredChannelCount == 2
            && getSelectedMicrophones().countNumberOfSetBits() == 2);
        if (lastError.isNotEmpty())
        {
            statusLabel.setText (juce::String::fromUTF8 ("오류: ") + lastError, juce::dontSendNotification);
            return;
        }
        const auto count = engine.measurementInputMask().countNumberOfSetBits();
        juce::String status = engine.measurementMicrophoneName() + "\n" + engine.measurementMicrophoneStatus();
        if (requiredChannelCount == 2 && count < 2)
            status += juce::String::fromUTF8 ("\n양 귀 측정에는 서로 다른 마이크 입력 2개가 필요합니다. 모노 마이크는 무지향 측정에서 사용하세요.");
        statusLabel.setText (status, juce::dontSendNotification);
    }

    MeasurementAudioEngine& engine;
    juce::AudioDeviceManager& manager;
    bool studioLayout = false;
    measurement_ui::MeasurementMicrophoneSelector microphoneSelector;
    std::function<void()> onChanged;
    std::function<bool()> isBlocked;
    std::vector<std::unique_ptr<juce::ToggleButton>> channelToggles;
    juce::Label titleLabel;
    juce::Label channelsLabel;
    juce::Label statusLabel;
    juce::Label leftInputLabel, rightInputLabel;
    juce::ComboBox leftInputBox, rightInputBox;
    juce::TextButton swapEarsButton { juce::String::fromUTF8 ("좌우 귀 입력 바꾸기") };
    bool earsSwapped = false;
    juce::String lastError;
    juce::String lastInputRequest;
    juce::String lastUiSignature;
    bool refreshing = false;
    int requiredChannelCount = 2;
    juce::BigInteger selectedMicrophones;
};

MeasurementComponent::MeasurementComponent (AppStateStore& stateStore)
    : appStateStore (stateStore),
      ownedAudioEngine (std::make_unique<MeasurementAudioEngine>()),
      audioEngine (*ownedAudioEngine)
{
    juce::String error;
    audioEngine.attachMicrophonePreferences (appStateStore);
    audioEngine.initialise (error, appStateStore.loadAudioDeviceStateXml());
    initialiseComponent (error);
}

MeasurementComponent::MeasurementComponent (AppStateStore& stateStore,
                                             MeasurementAudioEngine& processorMeasurementSession,
                                             PageMode pageModeToUse,
                                             DevicePanelFactory devicePanelFactory,
                                             std::shared_ptr<measurements::RoomCorrectionWorkspace> workspaceToUse,
                                             head_tracking::HeadTrackingService* headTrackingServiceToUse)
    : appStateStore (stateStore),
      audioEngine (processorMeasurementSession),
      processorIntegrated (true),
      pageMode (pageModeToUse),
      roomCorrectionWorkspace (std::move (workspaceToUse)),
      headTrackingService (headTrackingServiceToUse)
{
    audioEngine.attachMicrophonePreferences (appStateStore);
    if (devicePanelFactory != nullptr)
        measurementDevicePanel = devicePanelFactory();
    initialiseComponent ({});
}

void MeasurementComponent::initialiseComponent (const juce::String& audioInitialisationError)
{
    addChildComponent (inlineFeatureHost);
    inlineFeatureHost.onStackChanged = [this] { handleInlineFeatureStackChanged(); };
    addAndMakeVisible (workflowHeader);
    addAndMakeVisible (earSetup);
    audioEngine.getDeviceManager().addChangeListener (this);
    audioInitialisationDiagnosticError = audioInitialisationError;
    inputDiagnosticSummary.setComponentID ("measurement-input-diagnostics-summary");
    inputDiagnosticDetails.setComponentID ("measurement-input-diagnostics-details");
    copyInputDiagnosticsButton.setComponentID ("measurement-input-diagnostics-copy");
    addAndMakeVisible (inputDiagnosticSummary);
    inputDiagnosticSummary.setText (juce::String::fromUTF8 ("문제 신고용 진단\n문제가 있으면 보고서를 새로 고치거나 복사하세요. 오디오, 장치, 측정 상태가 포함됩니다."), juce::dontSendNotification);
    inputDiagnosticSummary.setJustificationType (juce::Justification::topLeft);
    inputDiagnosticSummary.setMinimumHorizontalScale (1.0f);
    addAndMakeVisible (inputDiagnosticDetails);
    inputDiagnosticDetails.setMultiLine (true);
    inputDiagnosticDetails.setReadOnly (true);
    inputDiagnosticDetails.setScrollbarsShown (true);
    inputDiagnosticDetails.setText (juce::String::fromUTF8 ("보고서 새로 고침으로 현재 상태를 확인하거나 진단 복사로 문제 신고에 첨부하세요."));
    addAndMakeVisible (refreshDiagnosticsButton);
    refreshDiagnosticsButton.setComponentID ("measurement-diagnostics-refresh");
    refreshDiagnosticsButton.onClick = [this] { updateInputDiagnostics (true); };
    addAndMakeVisible (copyInputDiagnosticsButton);
    copyInputDiagnosticsButton.onClick = [this]
    {
        updateInputDiagnostics (true);
        juce::SystemClipboard::copyTextToClipboard (inputDiagnosticDetails.getText());
    };

    // Physical L/R roles belong to the measurement in both entry points.
    // Standalone capture retains its full device configuration panel below.
    {
        measurementInputSelector = std::make_unique<MeasurementInputSelectorComponent> (
            audioEngine,
            [this]
            {
                handleBinauralInputSelectionChanged();
                appStateStore.saveAudioDeviceStateXml (audioEngine.serialiseDeviceState());
                if (isOmnidirectionalMode()
                    && omnidirectionalComponent != nullptr)
                    omnidirectionalComponent->refreshChannelChoices();
                refreshPreferredContentSize();
                updateSummary();
            },
            [this] { return deviceConfigurationLocked || isMeasurementWorkActive(); });
        lastBinauralInputs = selectedBinauralInputChannels();
        lastBinauralInputDeviceIdentity = audioEngine.measurementMicrophoneId() + "|"
            + audioEngine.measurementMicrophoneName();
    }
    if (! processorIntegrated && ! ux_lab::isReviewMode())
    {
        // JUCE's selector enumerates real devices in its constructor. Review
        // retains the measurement controls and disconnected diagnostic instead.
        audioSelector = std::make_unique<juce::AudioDeviceSelectorComponent> (audioEngine.getDeviceManager(),
                                                                              1, 256, 0, 256,
                                                                              false, false, true, false);
    }
    previewPlot = std::make_unique<measurement_ui::MeasurementResultPlotComponent>();
    liveMonitor = std::make_unique<measurement_ui::MeasurementLiveMonitorComponent>();
    liveMonitor->setChannels ({ { juce::String::fromUTF8 ("왼쪽 귀 마이크"), juce::Colour (0xff1f5f86) },
                               { juce::String::fromUTF8 ("오른쪽 귀 마이크"), juce::Colour (0xffa83c35) } });
    liveMonitor->setNumericReadoutsVisible (true);

    if (audioSelector != nullptr)
    {
        addAndMakeVisible (*audioSelector);
        addAndMakeVisible (standaloneAsioAttribution);
        standaloneAsioAttribution.setVisible (ui::AsioAttributionComponent::preferredHeight > 0);
        addAndMakeVisible (reconnectDeviceButton);
        reconnectDeviceButton.setComponentID ("measurement-reconnect-device");
        reconnectDeviceButton.setTooltip (juce::String::fromUTF8 ("선택한 입출력 장치를 다시 검색하고 연결합니다. 중단된 측정은 다시 시작해야 합니다."));
        reconnectDeviceButton.onClick = [this]
        {
            if (audioEngine.requestDeviceRecovery())
            {
                updateStatus (juce::String::fromUTF8 ("선택한 오디오 장치를 다시 연결하는 중..."));
                appendLog ("Manual audio device recovery requested.");
            }
            else
                updateStatus (juce::String::fromUTF8 ("다시 연결하기 전에 측정을 완료하거나 중지하세요."));
        };
    }
    if (measurementInputSelector != nullptr)
        addAndMakeVisible (*measurementInputSelector);
    if (measurementDevicePanel != nullptr)
    {
        addAndMakeVisible (*measurementDevicePanel);
        measurementDevicePanel->setPreferredHeightChangedCallback ([this] { refreshPreferredContentSize(); });
    }
    addAndMakeVisible (*previewPlot);
    addAndMakeVisible (*liveMonitor);
    addAndMakeVisible (resultsControls);
    addAndMakeVisible (terminalEditor);

    for (auto* label : { &titleLabel, &measurementModeLabel, &statusLabel, &audioLabel, &actionsLabel, &captureActionsLabel, &resultsLabel, &previewLabel,
                          &calibrationLabel, &micCalibrationStatusLabel, &levelBandLabel, &measurementSourceLabel,
                         &headTrackingMeasurementLabel, &headTrackingGuidanceLabel,
                         &sweepRangeLabel, &sweepRangeToLabel, &sweepDurationLabel, &sweepGainLabel, &stageLabel, &previewModeLabel,
                         &smoothingLabel, &itdGuideLabel, &logLabel })
    {
        addAndMakeVisible (*label);
        label->setColour (juce::Label::textColourId, ui::textColour());
    }

    titleLabel.setText (pageMode == PageMode::omnidirectionalOnly ? juce::String::fromUTF8("무지향 측정")
                                                                  : juce::String::fromUTF8("양 귀 측정"),
                        juce::dontSendNotification);
    titleLabel.setFont (juce::FontOptions (26.f, juce::Font::bold));
    // Korean display captions; stable control IDs and saved values are unchanged.
    channelLevelsButton.setButtonText (juce::String::fromUTF8 ("채널 레벨..."));
    impulseWindowButton.setButtonText (juce::String::fromUTF8 ("IR 구간"));
    applyMicCalibrationToggle.setButtonText (juce::String::fromUTF8 ("보정 사용"));
    headTrackingMeasurementToggle.setButtonText (juce::String::fromUTF8 ("머리 추적 BRIR - 9개 위치"));
    reconnectDeviceButton.setButtonText (juce::String::fromUTF8 ("다시 연결"));
    refreshDiagnosticsButton.setButtonText (juce::String::fromUTF8 ("보고서 새로 고침"));
    copyInputDiagnosticsButton.setButtonText (juce::String::fromUTF8 ("진단 복사"));

    measurementModeLabel.setText (juce::String::fromUTF8("측정 유형"), juce::dontSendNotification);
    audioLabel.setText (processorIntegrated ? juce::String::fromUTF8("측정 입력") : juce::String::fromUTF8("오디오 장치"), juce::dontSendNotification);
    measureButton.setComponentID("measurement.capture.start");checkLevelsButton.setComponentID("measurement.capture.levelCheck");statusLabel.setComponentID("measurement.capture.state");
    measurement_ui::styleWorkflowSection(actionsLabel,1);
    measurement_ui::styleWorkflowSection(captureActionsLabel,2);
    measurement_ui::styleWorkflowSection(resultsLabel,3);
    actionsLabel.setComponentID("measurement.setup.title");captureActionsLabel.setComponentID("measurement.capture.title");resultsLabel.setComponentID("measurement.review.title");
    previewLabel.setText (juce::String::fromUTF8("도달 시간·미리 보기"), juce::dontSendNotification);
    calibrationLabel.setText (juce::String::fromUTF8("양 귀 마이크 좌·우 차이 보정"), juce::dontSendNotification);
    for (auto* sectionTitle : { &actionsLabel, &resultsLabel, &previewLabel, &calibrationLabel })
        sectionTitle->setFont (juce::FontOptions (22.0f, juce::Font::bold));
    levelBandLabel.setText (juce::String::fromUTF8("레벨 확인 대역"), juce::dontSendNotification);
    measurementSourceLabel.setText (juce::String::fromUTF8("측정 신호 소스"), juce::dontSendNotification);
    headTrackingMeasurementLabel.setText (juce::String::fromUTF8("머리 추적 측정"), juce::dontSendNotification);
    headTrackingGuidanceLabel.setJustificationType (juce::Justification::centredLeft);
    headTrackingGuidanceLabel.setMinimumHorizontalScale (0.8f);
    headTrackingGuidanceLabel.setText (juce::String::fromUTF8("9개 위치 / 18회 스윕. 이 측정을 사용하려면 머리 추적을 연결하고 시작하세요."),
                                       juce::dontSendNotification);
    sweepRangeLabel.setText (juce::String::fromUTF8("스윕 대역"), juce::dontSendNotification);
    sweepRangeToLabel.setText ("to", juce::dontSendNotification);
    sweepRangeToLabel.setJustificationType (juce::Justification::centred);
    sweepDurationLabel.setText (juce::String::fromUTF8("스윕 시간"), juce::dontSendNotification);
    sweepGainLabel.setText (juce::String::fromUTF8("재생 게인"), juce::dontSendNotification);
    stageLabel.setText (juce::String::fromUTF8("단계"), juce::dontSendNotification);
    previewModeLabel.setText (juce::String::fromUTF8("미리 보기"), juce::dontSendNotification);
    smoothingLabel.setText (juce::String::fromUTF8("평활화"), juce::dontSendNotification);
    logLabel.setText (juce::String::fromUTF8("명령·로그"), juce::dontSendNotification);
    statusLabel.setJustificationType (juce::Justification::topLeft);
    micCalibrationStatusLabel.setJustificationType (juce::Justification::topLeft);
    micCalibrationStatusLabel.setMinimumHorizontalScale (1.0f);
    itdGuideLabel.setJustificationType (juce::Justification::topLeft);
    itdGuideLabel.setFont (juce::FontOptions (16.0f));
    itdGuideLabel.setMinimumHorizontalScale (0.8f);

    terminalEditor.setMultiLine (true);
    terminalEditor.setReadOnly (true);
    terminalEditor.setScrollbarsShown (true);

    levelBandBox.addItem (juce::String::fromUTF8("스피커 (500–8000 Hz)"), 1);
    levelBandBox.addItem (juce::String::fromUTF8("저역 (20–200 Hz)"), 2);
    levelBandBox.addItem (juce::String::fromUTF8("전체 대역 (20–8000 Hz)"), 3);
    levelBandBox.setSelectedId (1);
    measurementSourceBox.addItem (juce::String::fromUTF8("양쪽 재생 입력 (L / R)"), 1);
    measurementSourceBox.addItem (juce::String::fromUTF8("왼쪽 재생 입력"), 2);
    measurementSourceBox.addItem (juce::String::fromUTF8("오른쪽 재생 입력"), 3);
    measurementSourceBox.setTooltip (juce::String::fromUTF8 ("스윕을 보낼 재생 입력을 선택하세요. 마이크 채널은 측정 마이크 입력에서 선택합니다."));
    measurementSourceBox.setSelectedId (1);
    stageBox.addItem (juce::String::fromUTF8("원시 녹음"), 1);
    stageBox.addItem (juce::String::fromUTF8("역컨볼루션 IR"), 2);
    stageBox.addItem (juce::String::fromUTF8("최종 BRIR"), 3);
    stageBox.setSelectedId (3);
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
    measurementModeBox.addItem (juce::String::fromUTF8("프로세서 입력 / 양 귀"), 1);
    measurementModeBox.addItem (juce::String::fromUTF8("물리 출력 / 무지향"), 2);
    measurementModeBox.setSelectedId (pageMode == PageMode::omnidirectionalOnly ? 2 : 1,
                                      juce::dontSendNotification);

    for (auto* combo : { &measurementModeBox, &levelBandBox, &measurementSourceBox, &stageBox, &previewModeBox, &smoothingBox })
        addAndMakeVisible (*combo);

    for (auto* button : { &checkLevelsButton, &measureButton, &measureMicCalibrationButton,
                          &exportMicCalibrationButton,
                          &impulseWindowButton,
                          &loadMicCalibrationButton, &clearMicCalibrationButton })
    {
        addAndMakeVisible (*button);
        ui::styleSecondaryButton (*button);
    }

    ui::stylePrimaryButton (measureButton);
    ui::stylePrimaryButton (measureMicCalibrationButton);
    ui::styleDangerButton (clearMicCalibrationButton);

    for (auto* toggle : { &applyMicCalibrationToggle, &headTrackingMeasurementToggle })
        addAndMakeVisible (*toggle);
    const auto headTrackingCaptureAvailable = processorIntegrated && headTrackingService != nullptr;
    headTrackingMeasurementToggle.setVisible (headTrackingCaptureAvailable);
    headTrackingMeasurementLabel.setVisible (headTrackingCaptureAvailable);
    headTrackingGuidanceLabel.setVisible (headTrackingCaptureAvailable);
    headTrackingMeasurementToggle.setComponentID ("head-tracked-brir-capture-toggle");
    headTrackingGuidanceLabel.setComponentID ("head-tracked-brir-capture-guidance");
    headTrackingMeasurementToggle.setTitle (juce::String::fromUTF8 ("안내에 따라 9개 위치에서 머리 추적 BRIR 측정"));
    headTrackingGuidanceLabel.setTooltip (juce::String::fromUTF8 ("다음 머리 위치와 측정 진행 상황입니다."));
    headTrackingMeasurementToggle.setTooltip (juce::String::fromUTF8 ("좌우 9개 위치에서 전체 BRIR을 측정합니다. 프로세서 입력 양쪽을 항상 측정합니다 (총 18회 스윕)."));

    for (auto* slider : { &sweepDurationSlider, &sweepGainSlider, &sweepStartSlider, &sweepEndSlider })
    {
        addAndMakeVisible (*slider);
        slider->setColour (juce::Slider::thumbColourId, juce::Colour (0xffc26d32));
        slider->setColour (juce::Slider::trackColourId, ui::accentColour());
    }

    sweepDurationSlider.setRange (1.0, 10.0, 0.1);
    sweepDurationSlider.setValue (5.0);
    sweepDurationSlider.setTextValueSuffix (" s");
    addAndMakeVisible(channelLevelsButton);channelLevelsButton.onClick=[this]{openChannelLevels();};
    sweepGainSlider.setRange (-24.0, 0.0, 0.1);
    sweepGainSlider.setValue (-18.0);
    sweepGainSlider.setTextValueSuffix (" dB");
    sweepStartSlider.setRange (measurements::minimumMeasurementStartHz (
                                   measurements::MeasurementDomain::binaural),
                               19999.0, 1.0);
    sweepStartSlider.setSkewFactorFromMidPoint (100.0);
    sweepStartSlider.setTextValueSuffix (" Hz");
    sweepEndSlider.setRange (11.0, 20000.0, 1.0);
    sweepEndSlider.setSkewFactorFromMidPoint (2000.0);
    sweepEndSlider.setTextValueSuffix (" Hz");
    const auto measurementPreferences = appStateStore.loadMeasurementPreferences();
    sweepStartSlider.setValue (
        juce::jlimit (sweepStartSlider.getMinimum(), sweepStartSlider.getMaximum(),
                      measurementPreferences.binauralSweepStartHz),
        juce::dontSendNotification);
    sweepEndSlider.setValue (
        juce::jlimit (sweepEndSlider.getMinimum(), sweepEndSlider.getMaximum(),
                      measurementPreferences.binauralSweepEndHz),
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
    };
    sweepEndSlider.onValueChange = [this]
    {
        if (sweepEndSlider.getValue() <= sweepStartSlider.getValue())
            sweepStartSlider.setValue (juce::jmax (sweepStartSlider.getMinimum(),
                                                  sweepEndSlider.getValue() - 1.0),
                                       juce::dontSendNotification);
    };
    stageBox.onChange = [this] { updatePreview(); };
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
    measurementSourceBox.onChange = [this]
    {
        updateActionButtons();
        updateMicCalibrationStatus();
    };
    headTrackingMeasurementToggle.onClick = [this]
    {
        const auto captureInProgress =
            headTrackedCaptureStage != HeadTrackedCaptureStage::inactive
            && headTrackedCaptureStage != HeadTrackedCaptureStage::complete;
        if (captureInProgress)
            headTrackingMeasurementToggle.setToggleState (true, juce::dontSendNotification);
        else if (headTrackedCaptureStage == HeadTrackedCaptureStage::complete
                 && ! headTrackingMeasurementToggle.getToggleState())
            headTrackedCaptureStage = HeadTrackedCaptureStage::inactive;
        updateHeadTrackedCaptureGuide();
        updateActionButtons();
    };
    checkLevelsButton.onClick = [this]
    {
        if (runningAction == MeasurementActionType::levelCheck)
            stopActiveAction();
        else
            beginLevelCheck();
    };
    measureButton.onClick = [this]
    {
        if (runningAction == MeasurementActionType::capture
            && activeWorkflow == CaptureWorkflow::brirMeasurement)
            stopActiveAction();
        else
            beginMeasureSequence();
    };
    measureMicCalibrationButton.setButtonText (juce::String::fromUTF8("보정 설계"));
    loadMicCalibrationButton.setButtonText (juce::String::fromUTF8("열기"));
    exportMicCalibrationButton.setButtonText (juce::String::fromUTF8("내보내기"));
    clearMicCalibrationButton.setVisible (false);
    applyMicCalibrationToggle.setVisible (true);
    applyMicCalibrationToggle.setTooltip (juce::String::fromUTF8 ("불러온 양 귀 마이크 L/R 차이 보정을 측정 결과에 적용"));
    measureMicCalibrationButton.onClick = [this]
    {
        if (runningAction == MeasurementActionType::capture
            && activeWorkflow == CaptureWorkflow::micCalibration)
            stopActiveAction();
        else
            beginMicCalibrationCapture();
    };
    resultsControls.onExport = [this] (measurement_ui::MeasurementExportFormat format)
    {
        exportMeasurementResult (format);
    };
    impulseWindowButton.onClick = [this] { openImpulseWindowSettings(); };
    resultsControls.onShowPathSelection = [this] (bool forExport, juce::Component& target)
    {
        showPathSelectionMenu (forExport, target);
    };
    exportMicCalibrationButton.onClick = [this] { exportMicCalibration(); };
    loadMicCalibrationButton.onClick = [this] { showMicCalibrationLoadMenu(); };
    clearMicCalibrationButton.onClick = [this] { clearMicCalibration(); };
    applyMicCalibrationToggle.setToggleState (false, juce::dontSendNotification);
    terminalEditor.setVisible (! processorIntegrated);
    logLabel.setVisible (! processorIntegrated);
    applyMicCalibrationToggle.onClick = [this] { applyMicCalibrationToggleChanged(); };
    refreshMicCalibrationApplyToggle();

    previewPlot->setSelectedSeriesCallback ([this] (const juce::String& stableId)
    {
        if (selectedPlotPathId != stableId) invalidateInlineFeatureEditor();
        selectedPlotPathId = stableId;
    });
    previewPlot->setSeriesVisibilityCallback ([this] (const juce::String& stableId, bool visible)
    {
        for (const auto& item : resultSet.pathsInDisplayOrder())
            if (measurements::measurementPathStableId (item.key) == stableId)
            {
                auto* path = resultSet.findPath (item.key);
                if (path == nullptr || path->visible == visible)
                    return;
                if (deviceConfigurationLocked || isMeasurementWorkActive())
                {
                    previewPlot->setSeriesVisible (stableId, path->visible);
                    return;
                }
                path->visible = visible;
                ++resultSelectionRevision;
                updateResultSelectionControls();
                return;
            }
    });

    if (pageMode != PageMode::binauralOnly)
    {
        omnidirectionalComponent = std::make_unique<OmnidirectionalMeasurementComponent> (
            appStateStore,
            audioEngine,
            [this] (bool locked) { setDeviceConfigurationLocked (locked); },
            roomCorrectionWorkspace);
        omnidirectionalComponent->onPreferredHeightChanged = [this] { handleInlineFeatureStackChanged(); };
        addChildComponent (*omnidirectionalComponent);
    }
    measurementModeBox.onChange = [this] { updateMeasurementMode(); };
    // Establish the capture family before the parent first asks for a height.
    // A queued initial ComboBox callback can otherwise change the microphone
    // card's height while an inline editor is being dismissed.
    updateMeasurementMode();
    const auto modeSelectorVisible = pageMode == PageMode::selectable;
    measurementModeLabel.setVisible (modeSelectorVisible);
    measurementModeBox.setVisible (modeSelectorVisible);
    if (omnidirectionalComponent != nullptr)
        omnidirectionalComponent->setVisible (isOmnidirectionalMode());

    applyTheme();
    updateActionButtons();
    setWantsKeyboardFocus (true);
    updateResultSelectionControls();
    updateSummary();
    updatePreview();
    resetLiveIndicators();
    appendLog (juce::String::fromUTF8("오디오 장치를 설정한 다음 레벨 확인, 측정 또는 보정 설계(양 귀 L/R)를 실행하세요."));
    appendLog (juce::String::fromUTF8("단축키: Enter / Space / M으로 측정을 시작하거나 진행 중인 작업을 중지합니다. Esc는 진행 중인 작업을 중지합니다."));
    appendLog (juce::String::fromUTF8("측정 앱을 초기화했습니다."));
    if (audioInitialisationError.isNotEmpty())
        appendLog (juce::String::fromUTF8("오디오 초기화 오류: ") + audioInitialisationError);
    for (auto& block : liveMonitorBlocks)
        block.reserve (liveMonitorBlockReserveSamples);
    if(studioMode())
    {
        measurementInputSelector->useStudioLayout([this]{resized();repaint();});
        const auto children=getChildren();
        for(auto* child:children)
            if(child!=&inlineFeatureHost&&child!=measurementInputSelector.get()&&child!=omnidirectionalComponent.get())removeChildComponent(child);
        for(auto* c:std::initializer_list<juce::Component*>{&studioMeters,&studioNext,&studioBack,&studioRun,&studioCheck,&studioStatus})addAndMakeVisible(c);
        if(!omnidirectionalComponent)
        {
            addAndMakeVisible(studioTracking);
            studioTracking.addChildComponent(headTrackingMeasurementToggle);
            studioTracking.addChildComponent(headTrackingGuidanceLabel);
        }
        studioNext.setComponentID("studio.sweep.next");studioBack.setComponentID("studio.sweep.back");
        studioSettings.setComponentID("studio.sweep.settings");
        studioCheck.setComponentID("studio.sweep.levelCheck");
        studioBand.setComponentID("studio.sweep.band");
        studioRun.setComponentID("studio.sweep.start");
        studioStatus.setComponentID("studio.sweep.state");
        studioStatus.setFont(juce::FontOptions(15.f));
        studioStatus.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(studioSettings);
        auto* omni=omnidirectionalComponent.get();
        studioMeters.mono=omni!=nullptr;
        addAndMakeVisible(studioBand);
        studioBand.bind(omni?omni->sweepStartSlider:sweepStartSlider,omni?omni->sweepEndSlider:sweepEndSlider,true);
        studioSettings.bind(omni?omni->durationSlider:sweepDurationSlider,omni?omni->gainSlider:sweepGainSlider);
        if(omni)
        {
            addAndMakeVisible(studioChannel);addAndMakeVisible(studioOutputs);
            studioChannel.bind(omni->measurementInputBox);
            studioOutputs.onClick=[this,omni]{
                juce::PopupMenu menu;
                for(int output:omni->getEligibleMeasurementOutputs())
                {
                    const auto& selected=omni->getSelectedMeasurementOutputs();
                    menu.addItem(output+1,studio::tr("출력 ")+juce::String(output+1),true,
                                 std::find(selected.begin(),selected.end(),output)!=selected.end());
                }
                menu.addSeparator();
                menu.addItem(100000,studio::tr("전체 선택 · 위치 변경 · 검증"));
                menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&studioOutputs),
                    [safe=juce::Component::SafePointer<MeasurementComponent>(this)](int id){
                        if(!safe||!id)return;
                        auto* target=safe->omnidirectionalComponent.get();
                        if(!target||target->isMeasurementOutputSelectionLocked())return;
                        if(id==100000)target->showMeasurementTargetMenu(&safe->studioOutputs);
                        else target->toggleMeasurementOutputSelection(id-1);
                    });
            };
            omni->onStudioResult=[this]{setStudioStep(3);};
        }
        studioCheck.onClick=[this,omni]{
            auto& check=omni?omni->checkLevelsButton:checkLevelsButton;
            if(check.isEnabled()&&check.onClick)check.onClick();
        };
        studioRun.onClick=[this,omni]{
            auto& run=omni?omni->measureButton:measureButton;
            if(run.isEnabled()&&run.onClick)run.onClick();
        };
        studioNext.onClick=[this]
        {
            if(isMeasurementWorkActive())return;
            if(studioStep==3)
            {
                if(omnidirectionalComponent)setStudioStep(1);
                else if(useStudioResult)useStudioResult();
                return;
            }
            setStudioStep(2);
        };
        studioBack.onClick=[this]{if(!isMeasurementWorkActive())setStudioStep(std::max(1,studioStep-1));};
        setStudioStep(1);syncStudio();
    }
    startTimerHz (15);
}

MeasurementComponent::~MeasurementComponent()
{
    inlineFeatureHost.onStackChanged = {};
    inlineFeatureHost.invalidate();
    cancelPendingUpdate();
    stopTimer();
    // Clear the owning pointer before the child's teardown callback re-enters
    // setDeviceConfigurationLocked(), so it cannot call back into a destructor.
    auto omnidirectionalToDestroy = std::move (omnidirectionalComponent);
    omnidirectionalToDestroy.reset();
    ++measurementCallbackGeneration;
    ++selectedExportOperationId;
    // A running WAV/JSON publication cannot be safely interrupted. Its job
    // owns immutable data and never waits for a message-thread response.
    selectedExportPool.removeAllJobs (true, -1);
    selectedExportInFlight = false;
    if (selectedExportLease)
        audioEngine.endMeasurementWorkflow (selectedExportLease.get());
    selectedExportLease.reset();
    audioEngine.cancelMeasurementCapture (this);
    measurementAnalysisPool.removeAllJobs (true, 5000);
    headTrackedBundleExportPool.removeAllJobs (true, 5000);
    audioEngine.endMeasurementPostProcessing (this);
    releaseMeasurementWorkflow();
    saveMeasurementPreferences();
    if (ownedAudioEngine != nullptr)
        appStateStore.saveAudioDeviceStateXml (audioEngine.serialiseDeviceState());
    audioEngine.getDeviceManager().removeChangeListener (this);
}

int MeasurementComponent::getPreferredContentHeight (int width) const
{
    if (hasInlineFeatureEditor())
    {
        if (auto* viewport = findParentComponentOfClass<juce::Viewport>())
            return juce::jmax (1, viewport->getMaximumVisibleHeight());
        return 720;
    }
    const auto contentWidth = juce::jmax (1, width - 48);
    if(studioMode())
    {
        const auto* view=findParentComponentOfClass<juce::Viewport>();
        return std::max(studioHeight,view?view->getMaximumVisibleHeight():0);
    }
    const auto twoColumns = measurement_ui::MeasurementPageLayout::usesSideBySideLayout (contentWidth,
                                                                                           measurementSectionGap);
    const auto sidebarWidth = twoColumns
        ? measurement_ui::MeasurementPageLayout::sidebarWidthFor (contentWidth, measurementSectionGap)
        : contentWidth;
    const auto workspaceWidth = twoColumns ? contentWidth - sidebarWidth - measurementSectionGap : contentWidth;
    const auto workspaceHeight = getWorkspacePreferredHeight (workspaceWidth);
    const auto sidebarHeight = twoColumns
        ? juce::jmax (getSidebarPreferredHeight (sidebarWidth), workspaceHeight + measurementSectionGap + 330)
        : getSidebarPreferredHeight (sidebarWidth);
    const auto bodyHeight = twoColumns ? juce::jmax (workspaceHeight, sidebarHeight)
                                       : workspaceHeight + measurementSectionGap + sidebarHeight;
    return (studioMode()?studioHeight:0)+24+(processorIntegrated?0:48)+bodyHeight+24
        + (isOmnidirectionalMode() ? 0 : workflowHeader.preferredHeight (contentWidth) + 8 + earSetup.preferredHeight (contentWidth) + 8);
}

int MeasurementComponent::getWorkspacePreferredHeight (int width) const
{
    if (isOmnidirectionalMode() && omnidirectionalComponent != nullptr)
        return omnidirectionalComponent->getPreferredContentHeight (width);

    const auto captureHeight =
        measurement_ui::BinauralMeasurementCardLayout::captureCardHeightFor (
            width, measurementSectionGap, measurementCardMinimumWidth);
    const auto resultsHeight =
        measurement_ui::BinauralMeasurementCardLayout::resultsCardHeightFor (
            width, measurementSectionGap, measurementCardMinimumWidth);

    return (measurementInputSelector&&!studioMode()?measurementInputSelector->getPreferredHeight(width)+measurementSectionGap:0)
        + measurement_ui::MeasurementWorkspaceLayout::preferredHeight (
        width,
        captureHeight,
        resultsHeight,
        measurement_ui::MeasurementWorkspaceLayout::preferredLiveMonitorHeight,
        measurementResultHeight,
        measurementSectionGap,
        measurementCardMinimumWidth);
}

int MeasurementComponent::getSidebarPreferredHeight (int width) const
{
    auto height = 0;
    if (measurementInputSelector != nullptr && isOmnidirectionalMode()&&!studioMode())
        height += measurementInputSelector->getPreferredHeight (width);
    if (height > 0)
        height += measurementSectionGap;

    if (measurementDevicePanel != nullptr)
        height += measurementDevicePanel->getPreferredHeight (width);
    else
        height += 580 + (audioSelector != nullptr ? ui::AsioAttributionComponent::preferredHeight : 0)
            + measurementSectionGap + 360;
    return height + 330 + measurementSectionGap;
}

void MeasurementComponent::setPreferredContentSizeChangedCallback (std::function<void()> callback)
{
    preferredContentSizeChangedCallback = std::move (callback);
}

void MeasurementComponent::refreshPreferredContentSize()
{
    if (preferredContentSizeChangedCallback != nullptr)
        preferredContentSizeChangedCallback();

    if (getWidth() > 0 && preferredContentSizeChangedCallback == nullptr)
    {
        setSize (getWidth(), getPreferredContentHeight (getWidth()));
        resized();
    }
}

bool MeasurementComponent::isMeasurementWorkActive() const noexcept
{
    return runningAction != MeasurementActionType::none
        || measurementAnalysisInFlight
        || headTrackedBundleExportInFlight
        || selectedExportInFlight
        || audioEngine.isMeasurementWorkflowBusy()
        || (omnidirectionalComponent != nullptr
            && omnidirectionalComponent->isActionActive());
}

void MeasurementComponent::setDeviceConfigurationLocked (bool locked)
{
    // Starting an action must retain completion delivery even if it was invoked
    // while the page's ancestor was hidden or before deferred activation ran.
    if (locked && ! isTimerRunning())
        startTimerHz (15);
    if (deviceConfigurationLocked == locked)
        return;

    if (locked) invalidateInlineFeatureEditor();
    deviceConfigurationLocked = locked;
    if (measurementInputSelector != nullptr)
        measurementInputSelector->setEnabled (! locked);
    if (audioSelector != nullptr)
        audioSelector->setEnabled (! locked);
    reconnectDeviceButton.setEnabled (! locked);
    if (measurementDevicePanel != nullptr)
        measurementDevicePanel->setMeasurementCaptureActive (locked);

    if (omnidirectionalComponent != nullptr)
        omnidirectionalComponent->setSharedSessionBusy (
            locked && ! omnidirectionalComponent->isActionActive());

    const auto interactionEnabled = ! locked;
    measurementSourceBox.setEnabled (interactionEnabled);
    headTrackingMeasurementToggle.setEnabled (interactionEnabled && headTrackingService != nullptr);
    levelBandBox.setEnabled (interactionEnabled);
    sweepStartSlider.setEnabled (interactionEnabled);
    sweepEndSlider.setEnabled (interactionEnabled);
    sweepDurationSlider.setEnabled (interactionEnabled);
    sweepGainSlider.setEnabled (interactionEnabled);
    channelLevelsButton.setEnabled(interactionEnabled);
    loadMicCalibrationButton.setEnabled (interactionEnabled);
    clearMicCalibrationButton.setEnabled (interactionEnabled);
    refreshMicCalibrationApplyToggle();
    exportMicCalibrationButton.setEnabled (interactionEnabled);
    updateResultSelectionControls();
    impulseWindowButton.setEnabled (
        interactionEnabled
        && getSelectedPreviewStage() == PreviewStage::finalBrir
        && ! resultSet.pathsInDisplayOrder().empty()
        && runningAction == MeasurementActionType::none
        && ! measurementAnalysisInFlight);
    updateActionButtons();
}

void MeasurementComponent::syncStudio()
{
    auto* omni=omnidirectionalComponent.get();
    const bool busy=isMeasurementWorkActive();
    const auto& check=omni?omni->checkLevelsButton:checkLevelsButton;
    const auto& run=omni?omni->measureButton:measureButton;
    studioCheck.setEnabled(check.isEnabled());studioCheck.setButtonText(check.getButtonText());
    studioRun.setEnabled(run.isEnabled());studioRun.setButtonText(run.getButtonText());
    studioNext.setEnabled(!busy&&(studioStep!=3||omni||bool(studioResult())));
    studioBack.setEnabled(!busy);
    studioSettings.sync();studioBand.sync();
    if(omni)
    {
        studioChannel.sync();
        studioOutputs.setButtonText(omni->targetOutputLabel.getText()+studio::tr(" · 출력 선택"));
        studioOutputs.setEnabled(!busy);
        studioStatus.setText(studioStep==3?omni->summaryLabel.getText():omni->captureActionStatus.getText(),juce::dontSendNotification);
        if(omni->captureActive&&studioStep!=2)setStudioStep(2);
    }
    else if(runningAction==MeasurementActionType::capture&&activeWorkflow==CaptureWorkflow::brirMeasurement&&studioStep!=2)setStudioStep(2);
    const auto level=[this](int channel){
        return diagnosticRawFresh&&observedInputDiagnostics.available[channel]
            ?juce::Decibels::gainToDecibels(observedInputDiagnostics.peakAbs[channel],-160.f):-160.f;
    };
    studioMeters.update(level(0),level(1));
}

void MeasurementComponent::setStudioStep(int step)
{
    studioStep=step;
    layoutStudio();repaint();
}
void MeasurementComponent::layoutStudio()
{
    if(!studioMode()||!measurementInputSelector)return;
    const bool setup=studioStep==1,capture=studioStep==2;
    const int w=getWidth(),half=(w-16)/2;
    measurementInputSelector->setVisible(setup);
    const studio::SetupCards cards(half,measurementInputSelector->microphoneHeight());
    studioTracking.setVisible(!omnidirectionalComponent && (setup || (capture && headTrackingMeasurementToggle.getToggleState())));
    studioTracking.setBounds(18,setup?cards.bottom()-88:422,half-36,88);
    headTrackingMeasurementToggle.setEnabled(setup && !isMeasurementWorkActive() && headTrackingService!=nullptr);
    headTrackingMeasurementToggle.setBounds(0,0,half-36,40);
    headTrackingGuidanceLabel.setBounds(0,42,half-36,44);
    const int bottom=setup?cards.bottom():72+346;
    if(setup)measurementInputSelector->setBounds(0,72,half,cards.height);
    if(auto* omni=omnidirectionalComponent.get())
    {
        // Keep its visibility-driven workspace and capture listeners active.
        omni->setBounds({});
        if(omni->resultHandoff.getParentComponent()!=this)addChildComponent(omni->resultHandoff);
        omni->resultHandoff.setVisible(studioStep==3);
        omni->resultHandoff.setBounds(32,222,w-64,omni->resultHandoff.preferredHeight(w-64));
        studioChannel.setVisible(setup);studioOutputs.setVisible(setup);
        const int first=72+measurementInputSelector->channelTop()+32;
        studioChannel.setBounds(20,first,half-40,40);
        studioOutputs.setBounds(20,first+55,half-40,40);
    }
    studioBand.setVisible(capture);studioBand.setBounds(32,308,w-64,84);
    studioSettings.setVisible(setup);studioSettings.setBounds(half+36,cards.settingsY(),half-40,84);
    studioCheck.setVisible(setup);
    studioCheck.setBounds(half+36,cards.actionY(),half-40,40);
    studioMeters.setVisible(studioStep!=3);
    studioMeters.setBounds(setup?half+36:32,setup?118:154,setup?half-40:w-64,90);
    studioRun.setVisible(capture);studioRun.setBounds(w-180,bottom+14,180,44);
    studioStatus.setBounds(setup?cards.statusBounds(half+36,half-40):studio::Box(32,capture?247:156,w-64,58));
    studioNext.setVisible(!capture);studioNext.setBounds(w-244,bottom+14,244,44);
    studioNext.setButtonText(studio::tr(setup?"다음 단계로 →":omnidirectionalComponent?"새 측정 →":"XTC에서 사용 →"));
    studioBack.setVisible(!setup);studioBack.setBounds(w-(capture?344:406),bottom+14,152,44);
    studioBack.setButtonText(studio::tr("이전 단계"));
    if(!omnidirectionalComponent)studioStatus.setText(setup?studio::tr("좌우 마이크의 입력 신호를 확인하세요."):statusLabel.getText(),juce::dontSendNotification);
}

void MeasurementComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour());
    if(studioMode())
    {
        const int w=getWidth(),half=(w-16)/2;
        studio::steps(g,{0,0,w,56},studioStep,{"준비","측정","결과"});
        if(studioStep==1)studio::card(g,{half+16,72,half,measurementInputSelector->getHeight()},studio::tr("실시간 입력 레벨"));
        else
        {
            const auto* omni=omnidirectionalComponent.get();
            studio::card(g,{0,72,w,346},studio::tr(studioStep==2?"스윕 측정":omni?"전지향성 측정 완료":"양 귀 측정 완료"));
            const auto summary=studioStep==2?juce::String((omni?omni->sweepStartSlider:sweepStartSlider).getValue(),0)+" – "+juce::String((omni?omni->sweepEndSlider:sweepEndSlider).getValue(),0)+" Hz    ·    "+juce::String((omni?omni->durationSlider:sweepDurationSlider).getValue(),1)+" s":omni?omni->captureActionStatus.getText():latestSanitySummary;
            studio::text(g,summary,{32,118,w-64,34});
        }
        return;
    }
    ui::paintCard (g, diagnosticsCard);
    if (isOmnidirectionalMode())
        return;

    for (const auto& card : { actionsCard, resultsCard, previewCard, audioCard, logCard })
        ui::paintCard (g, card);
}

void MeasurementComponent::resized()
{
    if (! inlineFeatureHost.active() && omnidirectionalComponent != nullptr
        && omnidirectionalComponent->isInlineFeatureEditorActive())
    {
        omnidirectionalComponent->setBounds (getLocalBounds());
        omnidirectionalComponent->toFront (false);
        return;
    }
    if (inlineFeatureHost.active())
    {
        inlineFeatureHost.setBounds (getLocalBounds());
        inlineFeatureHost.toFront (false);
        return;
    }
    if(studioMode())
    {
        layoutStudio();
        return;
    }
    auto area=getLocalBounds().withTrimmedTop(studioMode()?studioHeight:0).reduced(24);
    auto titleRow = area.removeFromTop (processorIntegrated?0:40);
    auto modeArea = pageMode == PageMode::selectable ? titleRow.removeFromRight (420)
                                                     : juce::Rectangle<int>();
    titleLabel.setBounds (titleRow);
    if (pageMode == PageMode::selectable)
    {
        measurementModeLabel.setBounds (modeArea.removeFromLeft (140));
        measurementModeBox.setBounds (modeArea.reduced (0, 4));
    }
    else
    {
        measurementModeLabel.setBounds ({});
        measurementModeBox.setBounds ({});
    }
    if(!processorIntegrated)area.removeFromTop(8);

    workflowHeader.setVisible (! isOmnidirectionalMode());
    earSetup.setVisible (! isOmnidirectionalMode());
    if (! isOmnidirectionalMode())
    {
        workflowHeader.setBounds (area.removeFromTop (workflowHeader.preferredHeight (area.getWidth())));
        area.removeFromTop (8);
        earSetup.setBounds (area.removeFromTop (earSetup.preferredHeight (area.getWidth())));
        area.removeFromTop (8);
    }

    const auto twoColumns = measurement_ui::MeasurementPageLayout::usesSideBySideLayout (area.getWidth(),
                                                                                           measurementSectionGap);
    const auto sidebarWidth = twoColumns
        ? measurement_ui::MeasurementPageLayout::sidebarWidthFor (area.getWidth(), measurementSectionGap)
        : area.getWidth();
    const auto workspaceWidth = twoColumns ? area.getWidth() - sidebarWidth - measurementSectionGap : area.getWidth();
    const auto workspaceHeight = getWorkspacePreferredHeight (workspaceWidth);
    const auto sidebarHeight = twoColumns
        ? juce::jmax (getSidebarPreferredHeight (sidebarWidth), workspaceHeight + measurementSectionGap + 330)
        : getSidebarPreferredHeight (sidebarWidth);
    const auto pageLayout = measurement_ui::MeasurementPageLayout::calculate (area,
                                                                               workspaceHeight,
                                                                               sidebarHeight,
                                                                               measurementSectionGap,
                                                                               sidebarWidth);
    auto sidebar = pageLayout.sidebar;
    if (measurementInputSelector != nullptr && isOmnidirectionalMode()&&!studioMode())
    {
        measurementInputSelector->setBounds (sidebar.removeFromTop (measurementInputSelector->getPreferredHeight (sidebar.getWidth())));
        sidebar.removeFromTop (measurementSectionGap);
    }
    // Keep support tools below the working area, after every device/log card.
    diagnosticsCard = sidebar.removeFromBottom (330);
    auto diagnosticsArea = diagnosticsCard.reduced (12);
    sidebar.removeFromBottom (measurementSectionGap);
    inputDiagnosticSummary.setBounds (diagnosticsArea.removeFromTop (76));
    diagnosticsArea.removeFromTop (6);
    auto reportButtons = diagnosticsArea.removeFromBottom (28);
    refreshDiagnosticsButton.setBounds (reportButtons.removeFromLeft ((reportButtons.getWidth() - 8) / 2));
    reportButtons.removeFromLeft (8);
    copyInputDiagnosticsButton.setBounds (reportButtons);
    diagnosticsArea.removeFromBottom (6);
    inputDiagnosticDetails.setBounds (diagnosticsArea);
    if (measurementDevicePanel != nullptr)
    {
        measurementDevicePanel->setBounds (sidebar.removeFromTop (measurementDevicePanel->getPreferredHeight (sidebar.getWidth())));
        audioCard = {};
        logCard = {};
        audioLabel.setBounds ({});
        terminalEditor.setBounds ({});
    }
    else
    {
        audioCard = sidebar.removeFromTop (580 + (audioSelector != nullptr
            ? ui::AsioAttributionComponent::preferredHeight : 0));
        sidebar.removeFromTop (measurementSectionGap);
        logCard = sidebar.removeFromTop (360);
    }

    auto d = audioCard.reduced (18);
    if (audioSelector != nullptr)
    {
        standaloneAsioAttribution.setBounds (d.removeFromBottom (ui::AsioAttributionComponent::preferredHeight));
        auto title = d.removeFromTop (28);
        reconnectDeviceButton.setBounds (title.removeFromRight (106));
        title.removeFromRight (8);
        audioLabel.setBounds (title);
        d.removeFromTop (8);
        audioSelector->setBounds (d);
    }
    else
        audioLabel.setBounds ({});

    auto l = logCard.reduced (18);
    logLabel.setBounds (l.removeFromTop (24));
    l.removeFromTop (8);
    terminalEditor.setBounds (l);

    auto main = pageLayout.workspace;
    if (isOmnidirectionalMode() && omnidirectionalComponent != nullptr)
    {
        actionsCard = {};
        resultsCard = {};
        previewCard = {};
        liveMonitor->setVisible (false);
        omnidirectionalComponent->setBounds (main);
        omnidirectionalComponent->toFront (false);
        return;
    }

    liveMonitor->setVisible (true);

    if(measurementInputSelector&&!studioMode())
    {
        measurementInputSelector->setBounds(main.removeFromTop(measurementInputSelector->getPreferredHeight(main.getWidth())));
        main.removeFromTop(measurementSectionGap);
    }
    const auto captureHeight =
        measurement_ui::BinauralMeasurementCardLayout::captureCardHeightFor (
            main.getWidth(), measurementSectionGap, measurementCardMinimumWidth);
    const auto resultsHeight =
        measurement_ui::BinauralMeasurementCardLayout::resultsCardHeightFor (
            main.getWidth(), measurementSectionGap, measurementCardMinimumWidth);
    const auto workspace = measurement_ui::MeasurementWorkspaceLayout::calculate (
        main,
        captureHeight,
        resultsHeight,
        measurement_ui::MeasurementWorkspaceLayout::preferredLiveMonitorHeight,
        measurementSectionGap,
        measurementCardMinimumWidth);
    actionsCard = workspace.captureCard;
    resultsCard = workspace.resultsCard;
    previewCard = workspace.previewCard;
    liveMonitor->setBounds (workspace.liveMonitor);

    auto a = actionsCard.reduced (18);
    a.setWidth (juce::jmin (a.getWidth(), 960));
    actionsLabel.setBounds (a.removeFromTop (24));
    a.removeFromTop (8);
    const auto layoutCaptureRow = [&] (juce::Label& label,
                                       juce::Component& control,
                                       juce::Component* trailing = nullptr)
    {
        auto row = a.removeFromTop (28);
        label.setBounds (row.removeFromLeft (150));
        if (trailing != nullptr)
        {
            auto tail = row.removeFromRight (132);
            row.removeFromRight (12);
            trailing->setBounds (tail);
        }
        control.setBounds (row);
        a.removeFromTop (8);
    };
    layoutCaptureRow (measurementSourceLabel, measurementSourceBox);
    if (headTrackingMeasurementToggle.isVisible())
    {
        auto headTrackingRow = a.removeFromTop (28);
        headTrackingMeasurementLabel.setBounds (headTrackingRow.removeFromLeft (150));
        headTrackingMeasurementToggle.setBounds (headTrackingRow);
        a.removeFromTop (4);
        headTrackingGuidanceLabel.setBounds (a.removeFromTop (28));
        a.removeFromTop (4);
    }
    auto row = a.removeFromTop (28);
    sweepRangeLabel.setBounds (row.removeFromLeft (150));
    const auto sweepValueWidth = juce::jmax (0, (row.getWidth() - 36) / 2);
    sweepStartSlider.setBounds (row.removeFromLeft (sweepValueWidth));
    sweepRangeToLabel.setBounds (row.removeFromLeft (36));
    sweepEndSlider.setBounds (row);
    a.removeFromTop (8);
    layoutCaptureRow (sweepDurationLabel, sweepDurationSlider);
    layoutCaptureRow (sweepGainLabel, sweepGainSlider);
    {auto gainArea=sweepGainSlider.getBounds();channelLevelsButton.setBounds(gainArea.removeFromRight(132));gainArea.removeFromRight(6);sweepGainSlider.setBounds(gainArea);}
    layoutCaptureRow (levelBandLabel, levelBandBox);
    captureActionsLabel.setBounds(a.removeFromTop(28));a.removeFromTop(8);
    const auto action=measurement_ui::MeasurementActionPairLayout::calculate(a.removeFromTop(measurement_ui::MeasurementActionPairLayout::preferredHeight(a.getWidth())));
    measureButton.setBounds(action.primary);checkLevelsButton.setBounds(action.secondary);
    a.removeFromTop(10);statusLabel.setBounds(a.removeFromTop(64));

    auto results = resultsCard.reduced (measurement_ui::BinauralMeasurementCardLayout::resultsCardInset);
    resultsLabel.setBounds (results.removeFromTop (measurement_ui::BinauralMeasurementCardLayout::resultsTitleHeight));
    results.removeFromTop (measurement_ui::BinauralMeasurementCardLayout::resultsTitleGap);
    resultsControls.setBounds (results.removeFromTop (
        measurement_ui::MeasurementResultsControls::preferredHeightFor (results.getWidth())));
    results.removeFromTop (measurement_ui::BinauralMeasurementCardLayout::resultsToCorrectionGap);
    auto correctionTitleRow = results.removeFromTop (measurement_ui::BinauralMeasurementCardLayout::correctionTitleHeight);
    constexpr auto correctionToggleWidth = 104;
    applyMicCalibrationToggle.setBounds (correctionTitleRow.removeFromRight (correctionToggleWidth));
    correctionTitleRow.removeFromRight (16);
    calibrationLabel.setBounds (correctionTitleRow);
    results.removeFromTop (measurement_ui::BinauralMeasurementCardLayout::correctionTitleGap);
    auto correctionActions = results.removeFromTop (measurement_ui::BinauralMeasurementCardLayout::correctionActionsHeight);
    const auto correctionActionWidth = juce::jmax (0, (correctionActions.getWidth() - 32) / 3);
    measureMicCalibrationButton.setBounds (correctionActions.removeFromLeft (correctionActionWidth));
    correctionActions.removeFromLeft (16);
    loadMicCalibrationButton.setBounds (correctionActions.removeFromLeft (correctionActionWidth));
    correctionActions.removeFromLeft (16);
    exportMicCalibrationButton.setBounds (correctionActions);
    results.removeFromTop (measurement_ui::BinauralMeasurementCardLayout::correctionStatusGap);
    micCalibrationStatusLabel.setBounds (results.removeFromTop (
        measurement_ui::BinauralMeasurementCardLayout::correctionStatusHeight));
    clearMicCalibrationButton.setBounds ({});

    auto p = previewCard.reduced (18);
    const auto separateControlsRow =
        measurement_ui::MeasurementPreviewHeaderLayout::usesSeparateControlsRow (p.getWidth());
    const auto separateContextRow =
        measurement_ui::MeasurementPreviewHeaderLayout::usesSeparateContextRow (p.getWidth());
    auto previewHeader = p.removeFromTop (
        measurement_ui::MeasurementPreviewHeaderLayout::heightFor (p.getWidth()));
    auto firstHeaderRow = previewHeader.removeFromTop (30);
    previewLabel.setBounds (firstHeaderRow.removeFromLeft (180));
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
        stageLabel.setBounds (contextRow.removeFromLeft (120));
        stageBox.setBounds (contextRow.removeFromLeft (240));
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
            stageLabel.setBounds (contextRow.removeFromLeft (120));
            stageBox.setBounds (contextRow.removeFromLeft (240));
        }
        else
        {
            firstHeaderRow.removeFromLeft (12);
            stageLabel.setBounds (firstHeaderRow.removeFromLeft (110));
            stageBox.setBounds (firstHeaderRow.removeFromLeft (220));
        }
    }
    p.removeFromTop (8);
    if (p.getWidth() < 900)
    {
        auto guide = p.removeFromBottom (190);
        p.removeFromBottom (12);
        previewPlot->setBounds (p);
        itdGuideLabel.setBounds (guide);
    }
    else
    {
        auto guide = p.removeFromRight (juce::jmax (360, p.getWidth() / 3));
        p.removeFromRight (12);
        previewPlot->setBounds (p);
        itdGuideLabel.setBounds (guide);
    }

}

void MeasurementComponent::applyTheme()
{
    auto& currentLookAndFeel = getLookAndFeel();
    ui::stylePopupLookAndFeel (currentLookAndFeel);
    currentLookAndFeel.setColour (juce::Label::textColourId, ui::textColour());
    ui::applyEditableTextColours (currentLookAndFeel, ui::controlBackgroundColour(), ui::textColour());
    currentLookAndFeel.setColour (juce::ToggleButton::textColourId, ui::textColour());
    currentLookAndFeel.setColour (juce::ToggleButton::tickColourId, ui::darkTickColour());

    titleLabel.setColour (juce::Label::textColourId, ui::textColour());
    ui::styleTextEditor (terminalEditor);
    ui::styleTextEditor (inputDiagnosticDetails);
    ui::restyleEditorContent (terminalEditor, juce::FontOptions (16.0f));

    ui::applyThemeRecursively (*this);
}

void MeasurementComponent::updateActionButtons()
{
    const auto levelCheckActive = runningAction == MeasurementActionType::levelCheck;
    const auto captureActive = runningAction == MeasurementActionType::capture
                            || measurementAnalysisInFlight;
    const auto measurementActive = captureActive
                                && activeWorkflow == CaptureWorkflow::brirMeasurement;
    const auto correctionActive = captureActive
                               && activeWorkflow == CaptureWorkflow::micCalibration;
    const auto actionActive = levelCheckActive || captureActive;
    const auto foreignWorkflow = audioEngine.isMeasurementWorkflowBusy() && ! measurementWorkflowLeaseHeld;
    const auto idleActionAvailable = ! actionActive && ! deviceConfigurationLocked && ! foreignWorkflow;
    if (measurementInputSelector != nullptr)
        measurementInputSelector->setEnabled (! deviceConfigurationLocked && ! foreignWorkflow);

    setActionButtonState (checkLevelsButton, juce::String::fromUTF8 ("레벨 확인"), levelCheckActive,
                          idleActionAvailable || levelCheckActive);
    setActionButtonState (measureButton, juce::String::fromUTF8("측정 시작"), measurementActive,
                          idleActionAvailable || measurementActive);
    if (headTrackingMeasurementToggle.isVisible())
        headTrackingMeasurementToggle.setEnabled ((!studioMode() || studioStep==1) && !actionActive && !deviceConfigurationLocked);
    const auto selectedSourceCanMeasureCorrection = measurementSourceBox.getSelectedId() == 2
                                                || measurementSourceBox.getSelectedId() == 3;
    setActionButtonState (measureMicCalibrationButton, juce::String::fromUTF8("보정 설계"), correctionActive,
                          correctionActive || (idleActionAvailable && selectedSourceCanMeasureCorrection));
    updateMicCalibrationStatus();
    const auto unavailable = deviceConfigurationLocked
        ? juce::String::fromUTF8 ("먼저 현재 측정이나 프로젝트 작업을 완료하세요.")
        : audioEngine.isMeasurementWorkflowBusy() && ! measurementWorkflowLeaseHeld
            ? juce::String::fromUTF8 ("다른 측정이 오디오를 사용 중입니다. 해당 측정으로 돌아가 완료하거나 취소하세요.")
            : juce::String();
    checkLevelsButton.setTooltip (unavailable.isNotEmpty() ? unavailable
        : juce::String::fromUTF8 ("측정 전에 노이즈를 재생해 마이크 레벨을 확인합니다. 다시 누르면 중지합니다."));
    measureButton.setTooltip (unavailable.isNotEmpty() ? unavailable
        : juce::String::fromUTF8 ("현재 처리 경로를 통과하는 선택된 재생 입력을 측정합니다. 다시 누르면 중지하며 이전 완료 결과는 유지됩니다."));
    updateWorkflowSummary();
}

void MeasurementComponent::updateWorkflowSummary()
{
    using measurement_ui::WorkflowStep;
    const bool tracking = headTrackingMeasurementToggle.getToggleState();
    auto step = WorkflowStep::setup;
    juce::String next = juce::String::fromUTF8 ("좌우 귀 마이크 배선을 확인한 뒤 레벨을 확인하세요.");
    if (selectedExportInFlight)
    { step = WorkflowStep::save; next = juce::String::fromUTF8 ("선택한 응답과 메타데이터를 저장 중입니다. 완료될 때까지 창을 열어 두세요. 필터는 적용되지 않습니다."); }
    else if (headTrackedBundleExportInFlight)
    { step = WorkflowStep::save; next = juce::String::fromUTF8 ("번들 저장과 검증이 끝날 때까지 기다리세요."); }
    else if (measurementAnalysisInFlight)
    { step = WorkflowStep::analysis; next = juce::String::fromUTF8 ("분석이 끝날 때까지 기다리세요. 이전 완료 결과는 유지됩니다."); }
    else if (runningAction == MeasurementActionType::levelCheck)
    { step = WorkflowStep::levelCheck; next = juce::String::fromUTF8 ("입력 한도를 넘지 않도록 레벨을 맞춘 뒤 레벨 확인을 중지하고 측정하세요."); }
    else if (headTrackedCaptureStage == HeadTrackedCaptureStage::awaitingAnchor)
    { step = WorkflowStep::capture; next = juce::String::fromUTF8 ("위치 안내를 따라 좌우 스윕이 진행되는 동안 움직이지 마세요."); }
    else if (runningAction == MeasurementActionType::capture)
    { step = WorkflowStep::capture; next = juce::String::fromUTF8 ("마이크와 머리를 움직이지 마세요. 중지를 누르면 현재 측정이 취소됩니다."); }
    else if (audioEngine.isMeasurementWorkflowBusy() && ! measurementWorkflowLeaseHeld)
        next = juce::String::fromUTF8 ("다른 측정이 진행 중입니다. 해당 측정을 완료하거나 취소한 뒤 시작하세요.");
    else if (completedHeadTrackedBundle || assembledResult.ready)
    { step = WorkflowStep::review; next = juce::String::fromUTF8 ("신호 품질과 도달 시간을 확인한 뒤 저장하세요. 응답 저장은 필터를 적용하지 않습니다."); }
    else if (leftPass.available || rightPass.available)
    { step = WorkflowStep::review; next = juce::String::fromUTF8 ("녹음된 재생 입력을 확인하고 나머지 L / R 입력을 측정해 BRIR을 완성하세요."); }
    if (microphoneCorrectionNeedsReload && step == WorkflowStep::setup)
        next = juce::String::fromUTF8 ("현재 입력 순서에 맞는 마이크 L/R 보정을 다시 불러오거나 측정하세요. 보정 없이 측정할 수도 있습니다. 기존 결과는 유지됩니다.");
    const auto pair = selectedBinauralInputChannels();
    const int setupBefore = earSetup.preferredHeight (juce::jmax (1, getWidth() - 48));
    earSetup.setSetup (pair, false, 1);
    const auto inputName = [] (int channel) { return channel >= 0 ? juce::String::fromUTF8 ("입력 ") + juce::String (channel + 1) : juce::String (juce::String::fromUTF8 ("선택 안 됨")); };
    const auto context = juce::String::fromUTF8 ("마이크: 왼쪽 귀 ") + inputName (pair[0]) + juce::String::fromUTF8 (", 오른쪽 귀 ") + inputName (pair[1])
        + (processorIntegrated ? juce::String::fromUTF8 (". 현재 입력 / XTC / 출력 처리 경로를 측정합니다.")
                               : juce::String::fromUTF8 (". 장치 출력 1 / 2를 측정합니다."));
    const int width = juce::jmax (400, getWidth() - 48);
    const int before = workflowHeader.preferredHeight (width);
    workflowHeader.setSummary (tracking ? juce::String::fromUTF8 ("좌우 머리 추적 BRIR") : juce::String::fromUTF8 ("스테레오 양 귀 응답"), step, context, next);
    if (before != workflowHeader.preferredHeight (width) || setupBefore != earSetup.preferredHeight (width))
    {
        refreshPreferredContentSize();
        resized();
    }
}

void MeasurementComponent::handleBinauralInputSelectionChanged()
{
    const auto pair = selectedBinauralInputChannels();
    const auto identity = audioEngine.measurementMicrophoneId() + "|" + audioEngine.measurementMicrophoneName();
    const bool remapped = pair != lastBinauralInputs || identity != lastBinauralInputDeviceIdentity;
    lastBinauralInputs = pair;
    lastBinauralInputDeviceIdentity = identity;
    if (isShowing() && ! isOmnidirectionalMode() && ! isMeasurementWorkActive())
        audioEngine.setLiveMonitorInputChannels (pair);
    if (remapped && loadedMicCalibration != nullptr)
    {
        // Loaded correction channels have no physical-input identity. Never
        // silently reinterpret their gains/delays after changing ear roles.
        microphoneCorrectionNeedsReload = true;
        loadedMicCalibrationCompensation.valid = false;
        applyMicCalibrationToggle.setToggleState (false, juce::dontSendNotification);
        refreshMicCalibrationApplyToggle();
        updateStatus (juce::String::fromUTF8 ("마이크 입력 역할이 바뀌었습니다. 현재 순서에 맞는 L/R 보정을 다시 불러오거나 측정하세요. 기존 응답은 유지되며 새 측정은 마이크 보정 없이 진행됩니다."));
    }
}

void MeasurementComponent::beginLevelCheck()
{
    if (headTrackedBundleExportInFlight)
    {
        updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 번들 내보내기가 끝난 뒤 다른 측정을 시작하세요."));
        return;
    }

    const auto deviceLifecycleBeforePreparation =
        audioEngine.getAudioDeviceLifecycleGeneration();
    juce::String error;
    if (! ensureMeasurementReady (true, false, error))
    {
        updateStatus (error);
        appendLog (error);
        return;
    }

    const auto sampleRate = audioEngine.getDeviceManager().getCurrentAudioDevice()->getCurrentSampleRate();
    MeasurementLevelCheckTarget target;
    target.route = processorIntegrated ? MeasurementSignalRoute::processorInput
                                       : MeasurementSignalRoute::deviceOutput;
    const auto measureSource = measurementSourceBox.getSelectedId();
    if (measureSource < 1 || measureSource > 3)
    {
        updateStatus (juce::String::fromUTF8 ("레벨 확인 전에 측정 신호 입력을 선택하세요."));
        appendLog ("Level check blocked: Measure Source is unavailable.");
        return;
    }
    target.outputChannels[0] = measureSource == 3 ? 1 : 0;
    target.outputChannels[1] = 1;
    target.outputChannelCount = measureSource == 1 ? 2 : 1;
    auto signals = buildLevelCheckSignals (sampleRate);
    if (! acquireMeasurementWorkflow (error))
    {
        updateStatus (error);
        appendLog (error);
        return;
    }
    if (deviceLifecycleBeforePreparation
        != measurementWorkflowDeviceLifecycleGeneration)
    {
        releaseMeasurementWorkflow();
        updateStatus (juce::String::fromUTF8 ("레벨 확인 준비 중 오디오 장치가 바뀌었습니다. 다시 시도하세요."));
        appendLog ("Level check blocked by an audio-device lifecycle change during preparation.");
        return;
    }
    if (! audioEngine.startMeasurementLevelCheck (signals,
                                                   target,
                                                   (float) getPlaybackGainLinear(),
                                                   error,
                                                   selectedBinauralInputChannels(),
                                                   this))
    {
        releaseMeasurementWorkflow();
        updateStatus (error);
        appendLog (error);
        return;
    }

    runningAction = MeasurementActionType::levelCheck;
    setDeviceConfigurationLocked (true);
    resetLiveIndicators();
    updateStatus (juce::String::fromUTF8 ("레벨 확인 중입니다."));
    if (target.outputChannelCount == 2)
        appendLog ("Check Levels requested on both speakers with decorrelated noise.");
    else
        appendLog ("Check Levels requested on " + juce::String (target.outputChannels[0] == 0 ? "left" : "right") + " speaker.");
    appendLog (describeActiveDevice());
    appendLog ("Level check is running.");
}

void MeasurementComponent::beginMeasureSequence()
{
    if (headTrackedBundleExportInFlight)
    {
        updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 번들 내보내기가 끝난 뒤 다시 측정하세요."));
        return;
    }

    const auto deviceLifecycleBeforePreparation =
        audioEngine.getAudioDeviceLifecycleGeneration();
    juce::String error;
    if (! ensureMeasurementReady (true, true, error))
    {
        updateStatus (error);
        appendLog (error);
        return;
    }

    const auto headTrackedCapture = headTrackingMeasurementToggle.isVisible()
                                && headTrackingMeasurementToggle.getToggleState();
    if (headTrackedCapture && headTrackingService == nullptr)
    {
        updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 측정은 SPARC DSP 내부 측정 페이지에서만 사용할 수 있습니다."));
        return;
    }

    const auto measureSource = headTrackedCapture ? 1 : measurementSourceBox.getSelectedId();
    if (measureSource < 1 || measureSource > 3)
    {
        updateStatus (juce::String::fromUTF8 ("측정 신호 입력을 먼저 선택하세요."));
        appendLog ("Measurement blocked: Measure Source is unavailable.");
        return;
    }

    const auto sampleRate = audioEngine.getDeviceManager().getCurrentAudioDevice()->getCurrentSampleRate();
    const auto resolvedSweep = resolveCurrentSweep (sampleRate);
    if (! resolvedSweep.valid)
    {
        updateStatus (resolvedSweep.error);
        appendLog ("Measurement blocked: " + resolvedSweep.error);
        return;
    }
    saveMeasurementPreferences();
    activePreparedSweep = BrirMeasurementProcessor::prepareSweep (resolvedSweep.definition);
    if (activePreparedSweep.playbackSignal.empty())
    {
        updateStatus (juce::String::fromUTF8 ("측정 스윕을 준비하지 못했습니다."));
        appendLog ("Measurement blocked: sweep preparation failed.");
        return;
    }
    if (! acquireMeasurementWorkflow (error))
    {
        updateStatus (error);
        appendLog (error);
        return;
    }
    if (deviceLifecycleBeforePreparation
        != measurementWorkflowDeviceLifecycleGeneration)
    {
        releaseMeasurementWorkflow();
        updateStatus (juce::String::fromUTF8 ("측정 준비 중 오디오 장치가 바뀌었습니다. 다시 시도하세요."));
        appendLog ("Measurement blocked by an audio-device lifecycle change during preparation.");
        return;
    }
    stagedMeasurementPassRuntimeSnapshots.clear();
    pendingMeasurementSources.clear();
    stagedMeasurementPasses.discard();
    if (headTrackedCapture)
    {
        measurementSourceBox.setSelectedId (1, juce::dontSendNotification);
        pendingMeasurementSources = { 0, 1 };
        headTrackedAnchors.assign (headTrackedTargets.size(), {});
        for (size_t index = 0; index < headTrackedTargets.size(); ++index)
        {
            const auto& target = headTrackedTargets[index];
            auto& anchor = headTrackedAnchors[index];
            anchor.id = target.id;
            anchor.canonicalLateralPosition = target.canonicalLateralPosition;
            anchor.role = target.role;
        }
        centerPasses = {};
        headTrackedLeftRawLateralDelta = 0.0;
        headTrackedCaptureOrderIndex = 0;
        headTrackedCapturingAnchorIndex = 0;
        headTrackingPoseStabilitySamples.clear();
        headTrackedCaptureStage = HeadTrackedCaptureStage::awaitingAnchor;
    }
    else if (measureSource == 2)
        pendingMeasurementSources.push_back (0);
    else if (measureSource == 3)
        pendingMeasurementSources.push_back (1);
    else
        pendingMeasurementSources = { 0, 1 };
    if (! headTrackedCapture)
        stagedMeasurementPasses.begin (measureSource != 3, measureSource != 2);
    pendingMeasurementSourceIndex = 0;
    measureSequenceActive = ! pendingMeasurementSources.empty();
    activeWorkflow = CaptureWorkflow::brirMeasurement;
    ++measurementCallbackGeneration;
    resetLiveIndicators();
    updatePreview();
    updateSummary();
    appendLog ("Measure requested | " + describeActiveDevice());
    if (headTrackedCapture)
    {
        // Pose acquisition is part of the active measurement workflow even
        // before the first sweep starts. Keeping the action active makes the
        // Measure button become Stop and lets Escape cancel while waiting.
        runningAction = MeasurementActionType::capture;
        appendLog ("Head Tracking BRIR capture started: nine positions, 18 sweeps. Centre and the full left point establish the lateral coordinate mapping; the remaining points are checked against it.");
        updateHeadTrackedCaptureGuide();
        setDeviceConfigurationLocked (true);
        updateActionButtons();
        return;
    }
    appendLog ("Measure sequence started. Re-measuring a source replaces its existing input-to-microphone paths.");
    startNextMeasurementPass();
}

void MeasurementComponent::beginMicCalibrationCapture()
{
    if (headTrackedBundleExportInFlight)
    {
        updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 번들 내보내기가 끝난 뒤 양 귀 마이크 L/R 보정을 측정하세요."));
        return;
    }

    const auto deviceLifecycleBeforePreparation =
        audioEngine.getAudioDeviceLifecycleGeneration();
    juce::String error;
    if (! ensureMeasurementReady (true, true, error))
    {
        updateStatus (error);
        appendLog (error);
        return;
    }

    const auto sampleRate = audioEngine.getDeviceManager().getCurrentAudioDevice()->getCurrentSampleRate();
    const auto measureSource = measurementSourceBox.getSelectedId();
    if (measureSource < 1 || measureSource > 3)
    {
        updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 시작하기 전에 측정 신호 입력을 선택하세요."));
        appendLog ("Binaural L/R correction capture blocked: Measure Source is unavailable.");
        return;
    }
    if (measureSource == 1)
    {
        updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정에는 측정 신호 입력 L 또는 R 하나가 필요합니다."));
        appendLog ("Binaural L/R correction capture blocked: All Inputs is only available for Check Levels or BRIR measurement.");
        return;
    }
    const auto outputChannel = measureSource == 3 ? 1 : 0;
    const auto resolvedSweep = resolveCurrentSweep (sampleRate);
    if (! resolvedSweep.valid)
    {
        updateStatus (resolvedSweep.error);
        appendLog ("Binaural L/R correction blocked: " + resolvedSweep.error);
        return;
    }
    saveMeasurementPreferences();
    activePreparedSweep = BrirMeasurementProcessor::prepareSweep (resolvedSweep.definition);
    if (activePreparedSweep.playbackSignal.empty())
    {
        updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정 스윕 준비에 실패했습니다."));
        appendLog ("Binaural L/R correction blocked: sweep preparation failed.");
        return;
    }
    if (! acquireMeasurementWorkflow (error))
    {
        updateStatus (error);
        appendLog (error);
        return;
    }
    if (deviceLifecycleBeforePreparation
        != measurementWorkflowDeviceLifecycleGeneration)
    {
        releaseMeasurementWorkflow();
        updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정 준비 중 장치가 바뀌었습니다. 다시 시도하세요."));
        appendLog ("Binaural L/R correction blocked by an audio-device lifecycle change during preparation.");
        return;
    }
    micCalibrationPass = {};
    stagedMeasurementPassRuntimeSnapshots.clear();
    activeWorkflow = CaptureWorkflow::micCalibration;
    measureSequenceActive = false;
    ++measurementCallbackGeneration;
    resetLiveIndicators();
    updatePreview();
    updateSummary();
    appendLog ("Binaural L/R correction requested | " + describeActiveDevice());
    appendLog ("Binaural L/R correction uses selected speaker only and applies an extra -18.0 dB playback trim.");
    startMeasurementPass (outputChannel);
}

void MeasurementComponent::stopActiveAction()
{
    if (selectedExportInFlight)
    {
        updateStatus (juce::String::fromUTF8 ("선택한 응답과 메타데이터를 저장 중입니다. 파일 저장은 안전하게 중단할 수 없으니 완료될 때까지 기다리세요."));
        return;
    }
    if (runningAction == MeasurementActionType::none && ! measurementAnalysisInFlight
        && ! measurementWorkflowLeaseHeld)
        return;

    audioEngine.cancelMeasurementCapture (this);
    ++measurementCallbackGeneration;
    measurementAnalysisPool.removeAllJobs (true, 0);
    audioEngine.endMeasurementPostProcessing (this);
    measurementAnalysisInFlight = false;
    runningAction = MeasurementActionType::none;
    measureSequenceActive = false;
    pendingMeasurementSources.clear();
    pendingMeasurementSourceIndex = 0;
    activeWorkflow = CaptureWorkflow::none;
    abandonHeadTrackedCapture();
    releaseMeasurementWorkflow();
    setDeviceConfigurationLocked (false);
    updateStatus (juce::String::fromUTF8 ("측정 작업을 중지했습니다."));
    appendLog ("Measurement action stopped.");
}

bool MeasurementComponent::acquireMeasurementWorkflow (juce::String& error)
{
    if (measurementWorkflowLeaseHeld)
        return true;
    if (! audioEngine.beginMeasurementWorkflow (this))
    {
        error = juce::String::fromUTF8 ("다른 측정이 이미 진행 중입니다.");
        return false;
    }
    measurementWorkflowLeaseHeld = true;
    measurementWorkflowDeviceLifecycleGeneration =
        audioEngine.getAudioDeviceLifecycleGeneration();
    error.clear();
    return true;
}

void MeasurementComponent::releaseMeasurementWorkflow() noexcept
{
    if (! measurementWorkflowLeaseHeld)
        return;
    if (audioEngine.endMeasurementWorkflow (this))
    {
        measurementWorkflowLeaseHeld = false;
        measurementWorkflowDeviceLifecycleGeneration = 0;
    }
}

void MeasurementComponent::visibilityChanged()
{
    if (! isShowing())
    {
        inputDiagnosticsObserved = false;
        diagnosticRawFresh = diagnosticPreviewFresh = false;
        diagnosticCallbackAdvancedAt = diagnosticMeasurementAdvancedAt = diagnosticPreviewAdvancedAt = 0.0;
        if (! isMeasurementWorkActive()
            && (omnidirectionalComponent == nullptr || ! omnidirectionalComponent->isActionActive()))
            stopTimer();
        return;
    }

    startTimerHz (15);
    const auto omnidirectionalActionActive = omnidirectionalComponent != nullptr
        && omnidirectionalComponent->isActionActive();
    setDeviceConfigurationLocked (isMeasurementWorkActive() || omnidirectionalActionActive);
    activatePage();
}

void MeasurementComponent::activatePage()
{
    // Ancestor tab visibility does not invoke this child's visibilityChanged.
    // Rearm the timer that hidden idle pages stop; it owns BOTH meters and
    // capture completion dispatch. Keep tab activation bounded/coalesced.
    if (! isTimerRunning())
        startTimerHz (15);
    triggerAsyncUpdate();
}

void MeasurementComponent::handleAsyncUpdate()
{
    if (isShowing())
        refreshActivatedPage();
}

void MeasurementComponent::refreshActivatedPage()
{
    const auto workActive = isMeasurementWorkActive();
    setDeviceConfigurationLocked (workActive);
    auto layoutChanged = false;
    if (measurementInputSelector != nullptr)
    {
        if (! workActive)
            measurementInputSelector->setRequiredChannelCount (isOmnidirectionalMode() ? 1 : 2);
        layoutChanged = measurementInputSelector->refresh();
        handleBinauralInputSelectionChanged();
    }
    if (isOmnidirectionalMode()
        && omnidirectionalComponent != nullptr)
        layoutChanged = omnidirectionalComponent->refreshChannelChoices() || layoutChanged;
    if (! workActive)
    {
        const auto channels = isOmnidirectionalMode() && omnidirectionalComponent != nullptr
            ? std::array<int, 2> { omnidirectionalComponent->getSelectedDiagnosticInputChannel(), -1 }
            : selectedBinauralInputChannels();
        audioEngine.setLiveMonitorInputChannels (channels);
    }
    if (layoutChanged)
        refreshPreferredContentSize();
}

void MeasurementComponent::startNextMeasurementPass()
{
    if (measurementWorkflowLeaseHeld
        && measurementWorkflowDeviceLifecycleGeneration
            != audioEngine.getAudioDeviceLifecycleGeneration())
    {
        stopActiveAction();
        updateStatus (juce::String::fromUTF8 ("측정 결과를 확정하기 전에 오디오 장치가 바뀌어 측정을 중지했습니다."));
        appendLog ("Measurement pass transaction invalidated by an audio-device lifecycle change before commit.");
        return;
    }

    if (pendingMeasurementSourceIndex < pendingMeasurementSources.size())
    {
        startMeasurementPass (pendingMeasurementSources[pendingMeasurementSourceIndex]);
        return;
    }

    if (headTrackedCaptureStage == HeadTrackedCaptureStage::capturingAnchor)
    {
        finishHeadTrackedPositionCapture();
        return;
    }

    if (measurementWorkflowLeaseHeld
        && measurementWorkflowDeviceLifecycleGeneration
            != audioEngine.getAudioDeviceLifecycleGeneration())
    {
        stopActiveAction();
        updateStatus (juce::String::fromUTF8 ("완료 결과를 확정하기 전에 오디오 장치가 바뀌어 측정을 중지했습니다."));
        appendLog ("Completed measurement passes were discarded after an audio-device lifecycle change.");
        return;
    }

    const auto committedLeftChanged = stagedMeasurementPasses.isRequired (0);
    const auto committedRightChanged = stagedMeasurementPasses.isRequired (1);
    if (! stagedMeasurementPasses.commitInto (leftPass, rightPass))
    {
        runningAction = MeasurementActionType::none;
        measureSequenceActive = false;
        pendingMeasurementSources.clear();
        pendingMeasurementSourceIndex = 0;
        activeWorkflow = CaptureWorkflow::none;
        stagedMeasurementPasses.discard();
        stagedMeasurementPassRuntimeSnapshots.clear();
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        updateStatus (juce::String::fromUTF8 ("측정 실패: 결과가 불완전하여 확정하지 않았습니다."));
        appendLog ("Measurement pass transaction rejected an incomplete result set; previous results were preserved.");
        updateSummary();
        updatePreview();
        return;
    }

    measureSequenceActive = false;
    pendingMeasurementSources.clear();
    pendingMeasurementSourceIndex = 0;
    commitStagedMeasurementRuntimeSnapshots (committedLeftChanged, committedRightChanged);
    rebuildProcessedMeasurement (committedLeftChanged, committedRightChanged);
    runningAction = MeasurementActionType::none;
    activeWorkflow = CaptureWorkflow::none;
    releaseMeasurementWorkflow();
    setDeviceConfigurationLocked (false);

    if (latestSanityReport.severity == BrirSanitySeverity::failure)
        updateStatus (juce::String::fromUTF8 ("측정은 완료됐지만 신뢰도 검사에 실패했습니다. BRIR 사용 전에 기록을 확인하세요."));
    else if (latestSanityReport.severity == BrirSanitySeverity::warning)
        updateStatus (juce::String::fromUTF8 ("측정은 완료됐지만 신뢰도 경고가 있습니다. XTC 생성 전에 기록을 확인하세요."));
    else
        updateStatus (juce::String::fromUTF8 ("측정 결과를 갱신했습니다. 같은 소스와 마이크 채널의 기존 경로를 교체했습니다."));
    appendLog ("Measurement set updated.");
    if(studioMode()&&assembledResult.ready&&processedMeasurement)setStudioStep(3);
}

void MeasurementComponent::abandonHeadTrackedCapture()
{
    stagedMeasurementPasses.discard();
    stagedMeasurementPassRuntimeSnapshots.clear();
    if (headTrackedCaptureStage == HeadTrackedCaptureStage::inactive)
        return;
    headTrackedCaptureStage = HeadTrackedCaptureStage::inactive;
    headTrackedAnchors = {};
    centerPasses = {};
    headTrackingPoseStabilitySamples.clear();
    headTrackedLeftRawLateralDelta = 0.0;
    headTrackedCaptureOrderIndex = 0;
    headTrackedCapturingAnchorIndex = 0;
    updateHeadTrackedCaptureGuide();
}

void MeasurementComponent::abortHeadTrackedCaptureForPoseGuard (const juce::String& reason)
{
    audioEngine.cancelMeasurementCapture (this);
    audioEngine.endMeasurementPostProcessing (this);
    measurementAnalysisInFlight = false;
    ++measurementCallbackGeneration;
    measurementAnalysisPool.removeAllJobs (true, 0);
    runningAction = MeasurementActionType::none;
    measureSequenceActive = false;
    pendingMeasurementSources.clear();
    pendingMeasurementSourceIndex = 0;
    activeWorkflow = CaptureWorkflow::none;
    abandonHeadTrackedCapture();
    releaseMeasurementWorkflow();
    setDeviceConfigurationLocked (false);
    updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 측정 중단: ") + reason);
    appendLog ("Head Tracking BRIR capture aborted by pose guard: " + reason);
    updateSummary();
    updatePreview();
}

bool MeasurementComponent::validateHeadTrackedAnchorPose (int anchorIndex,
                                                           const juce::String& checkpoint,
                                                           juce::String& error) const
{
    if (headTrackingService == nullptr || anchorIndex < 0 || anchorIndex >= (int) headTrackedAnchors.size())
    {
        error = juce::String::fromUTF8 ("머리 추적 또는 확정한 기준 위치를 사용할 수 없습니다");
        return false;
    }

    const auto snapshot = headTrackingService->snapshot();
    if (snapshot.state != head_tracking::HeadTrackingRuntimeState::tracking
        || ! snapshot.freshness.isUsable()
        || ! snapshot.source.latestPose.has_value()
        || ! snapshot.source.latestPose->lateralCoordinate.has_value())
    {
        error = checkpoint + juce::String::fromUTF8 (": 추적 위치가 없거나 유효하지 않거나 오래됐습니다");
        return false;
    }
    if (! snapshot.hasReferencePose || ! snapshot.relativePose.has_value())
    {
        error = checkpoint + juce::String::fromUTF8 (": 추적 기준이 없습니다. 측정 전에 중심을 다시 맞추세요");
        return false;
    }

    const auto& acceptedAnchor = headTrackedAnchors[(size_t) anchorIndex];
    if (head_tracking::headTrackingSourceIdentity (snapshot)
        != acceptedAnchor.trackingSource)
    {
        error = checkpoint + juce::String::fromUTF8 (": 머리 추적 소스 또는 좌우축 설정이 바뀌었습니다");
        return false;
    }
    const auto& accepted = acceptedAnchor.rawPose;
    const auto& currentSample = *snapshot.source.latestPose;
    const auto& current = currentSample.pose;
    if (! head_tracking::isFinite (accepted) || ! head_tracking::isFinite (current))
    {
        error = checkpoint + juce::String::fromUTF8 (": 추적 위치가 유효하지 않습니다");
        return false;
    }

    if (currentSample.lateralCoordinate->space != acceptedAnchor.lateralCoordinateSpace)
    {
        error = checkpoint + juce::String::fromUTF8 (": 좌우 추적 좌표계가 바뀌었습니다");
        return false;
    }

    const auto lateralDrift = std::abs (currentSample.lateralCoordinate->value
                                      - acceptedAnchor.rawLateralCoordinate);
    if (lateralDrift > lateralHoldTolerance (acceptedAnchor.lateralCoordinateSpace))
    {
        error = checkpoint + juce::String::fromUTF8 (": 확정한 기준 위치에서 좌우로 벗어났습니다");
        return false;
    }

    if (! rotationIsNear (current, accepted, headPoseStabilityRotationDegrees))
    {
        error = checkpoint + juce::String::fromUTF8 (": 확정한 기준 방향에서 머리가 벗어났습니다");
        return false;
    }

    if (acceptedAnchor.lateralCoordinateSpace
            == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
        && (std::abs (current.yCentimetres - accepted.yCentimetres) > 1.0
            || std::abs (current.zCentimetres - accepted.zCentimetres) > 1.0))
    {
        error = checkpoint + juce::String::fromUTF8 (": 머리의 앞뒤 또는 위아래 위치가 1 cm 넘게 벗어났습니다");
        return false;
    }
    return true;
}

bool MeasurementComponent::acceptStableHeadPose (head_tracking::PoseSample& accepted, juce::String& error)
{
    if (headTrackingService == nullptr)
    {
        error = juce::String::fromUTF8 ("머리 추적을 사용할 수 없습니다.");
        return false;
    }

    const auto snapshot = headTrackingService->snapshot();
    if (snapshot.state != head_tracking::HeadTrackingRuntimeState::tracking
        || ! snapshot.freshness.isUsable()
        || ! snapshot.source.latestPose.has_value()
        || ! snapshot.source.latestPose->lateralCoordinate.has_value())
    {
        error = juce::String::fromUTF8 ("새 머리 추적 위치를 기다리는 중입니다.");
        headTrackingPoseStabilitySamples.clear();
        return false;
    }
    if (! snapshot.hasReferencePose || ! snapshot.relativePose.has_value())
    {
        error = juce::String::fromUTF8 ("측정 시작 전에 머리 추적 기준점을 설정하세요.");
        headTrackingPoseStabilitySamples.clear();
        return false;
    }

    const auto& sample = *snapshot.source.latestPose;
    if (headTrackingPoseStabilitySamples.empty()
        || headTrackingPoseStabilitySamples.back().sequence != sample.sequence)
        headTrackingPoseStabilitySamples.push_back (sample);

    while (! headTrackingPoseStabilitySamples.empty()
           && sample.receivedAtSeconds - headTrackingPoseStabilitySamples.front().receivedAtSeconds
                  > headPoseStabilitySeconds)
        headTrackingPoseStabilitySamples.erase (headTrackingPoseStabilitySamples.begin());

    if (headTrackingPoseStabilitySamples.empty()
        || sample.receivedAtSeconds - headTrackingPoseStabilitySamples.front().receivedAtSeconds
               < headPoseStabilitySeconds * 0.9)
    {
        error = juce::String::fromUTF8 ("0.5초 동안 움직이지 마세요.");
        return false;
    }

    const auto& referenceSample = headTrackingPoseStabilitySamples.front();
    const auto referenceLateral = *referenceSample.lateralCoordinate;
    for (const auto& stableSample : headTrackingPoseStabilitySamples)
    {
        if (! stableSample.lateralCoordinate.has_value()
            || stableSample.lateralCoordinate->space != referenceLateral.space
            || std::abs (stableSample.lateralCoordinate->value - referenceLateral.value)
                   > lateralHoldTolerance (referenceLateral.space)
            || ! rotationIsNear (stableSample.pose, referenceSample.pose,
                                 headPoseStabilityRotationDegrees)
            || (referenceLateral.space
                    == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
                && (std::abs (stableSample.pose.yCentimetres
                              - referenceSample.pose.yCentimetres) > 1.0
                    || std::abs (stableSample.pose.zCentimetres
                                 - referenceSample.pose.zCentimetres) > 1.0)))
        {
            error = juce::String::fromUTF8 ("좌우 위치와 정면을 보는 방향을 더 안정적으로 유지하세요.");
            return false;
        }
    }

    accepted = sample;
    return true;
}

void MeasurementComponent::updateHeadTrackedCapture()
{
    if (headTrackedCaptureStage != HeadTrackedCaptureStage::awaitingAnchor
        || headTrackedCaptureOrderIndex >= headTrackedCaptureOrder.size()
        || headTrackedAnchors.size() != headTrackedTargets.size())
        return;

    head_tracking::PoseSample pose;
    juce::String reason;
    if (! acceptStableHeadPose (pose, reason))
    {
        updateHeadTrackedCaptureGuide();
        return;
    }

    const auto anchorIndex = headTrackedCaptureOrder[headTrackedCaptureOrderIndex];
    const auto& target = headTrackedTargets[anchorIndex];
    const auto lateral = *pose.lateralCoordinate;
    const auto trackerSnapshot = headTrackingService->snapshot();
    if (trackerSnapshot.state != head_tracking::HeadTrackingRuntimeState::tracking
        || ! trackerSnapshot.freshness.isUsable()
        || ! trackerSnapshot.source.latestPose.has_value()
        || trackerSnapshot.source.latestPose->sequence != pose.sequence)
    {
        updateHeadTrackedCaptureGuide();
        return;
    }
    const auto trackingSourceIdentity =
        head_tracking::headTrackingSourceIdentity (trackerSnapshot);
    if (headTrackedCaptureOrderIndex != 0
        && trackingSourceIdentity
               != headTrackedAnchors[headTrackedCentreTargetIndex].trackingSource)
    {
        abortHeadTrackedCaptureForPoseGuard (
            juce::String::fromUTF8 ("9개 위치 측정 중 추적 소스나 좌우축 설정이 바뀌었습니다"));
        return;
    }

    if (headTrackedCaptureOrderIndex > 0)
    {
        if (lateral.space
                != headTrackedAnchors[headTrackedCentreTargetIndex].lateralCoordinateSpace
            || ! rotationIsNear (
                pose.pose, headTrackedAnchors[headTrackedCentreTargetIndex].rawPose,
                                 maximumAnchorRotationFromCenterDegrees))
        {
            updateHeadTrackedCaptureGuide();
            return;
        }
        if (lateral.space == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
            && (std::abs (pose.pose.yCentimetres
                          - headTrackedAnchors[headTrackedCentreTargetIndex].rawPose.yCentimetres) > 2.0
                || std::abs (pose.pose.zCentimetres
                             - headTrackedAnchors[headTrackedCentreTargetIndex].rawPose.zCentimetres) > 2.0))
        {
            updateHeadTrackedCaptureGuide();
            return;
        }

    }

    if (headTrackedCaptureOrderIndex == 1)
    {
        const auto delta = lateral.value
                         - headTrackedAnchors[headTrackedCentreTargetIndex].rawLateralCoordinate;
        const auto rawSpan = std::abs (delta);
        if (rawSpan < minimumHeadTrackedSpan (lateral.space)
            || rawSpan > maximumHeadTrackedSpan (lateral.space))
        {
            updateHeadTrackedCaptureGuide();
            return;
        }
        headTrackedLeftRawLateralDelta = delta;
    }
    else if (headTrackedCaptureOrderIndex > 1)
    {
        const auto rawSpan = std::abs (headTrackedLeftRawLateralDelta);
        const auto leftDirectionSign = headTrackedLeftRawLateralDelta < 0.0 ? -1.0 : 1.0;
        const auto expected = headTrackedAnchors[headTrackedCentreTargetIndex].rawLateralCoordinate
                            - target.canonicalLateralPosition * rawSpan * leftDirectionSign;
        // Match the bundle validator: accept at most 15% of one quarter-grid
        // interval, independent of the source coordinate unit.
        const auto canonicalError = std::abs (lateral.value - expected) / rawSpan;
        if (canonicalError > headTrackedCanonicalTargetTolerance)
        {
            updateHeadTrackedCaptureGuide();
            return;
        }
    }

    auto& anchor = headTrackedAnchors[(size_t) anchorIndex];
    anchor.id = target.id;
    anchor.canonicalLateralPosition = target.canonicalLateralPosition;
    anchor.role = target.role;
    anchor.rawLateralCoordinate = lateral.value;
    anchor.lateralCoordinateSpace = lateral.space;
    anchor.rawPose = pose.pose;
    anchor.capturedAtSeconds = pose.receivedAtSeconds;
    anchor.poseSequence = pose.sequence;
    anchor.rawLandmarkScore = trackerSnapshot.source.rawLandmarkScore;
    anchor.fitError = trackerSnapshot.source.fitError;
    anchor.trackingSource = trackingSourceIdentity;

    beginHeadTrackedPositionCapture();
}

void MeasurementComponent::beginHeadTrackedPositionCapture()
{
    headTrackingPoseStabilitySamples.clear();
    if (headTrackedCaptureStage != HeadTrackedCaptureStage::awaitingAnchor
        || headTrackedCaptureOrderIndex >= headTrackedCaptureOrder.size())
        return;

    headTrackedCapturingAnchorIndex = headTrackedCaptureOrder[headTrackedCaptureOrderIndex];
    headTrackedCaptureStage = HeadTrackedCaptureStage::capturingAnchor;

    stagedMeasurementPasses.begin (true, true);
    pendingMeasurementSourceIndex = 0;
    pendingMeasurementSources = { 0, 1 };
    appendLog ("Head Tracking BRIR: accepted "
               + headTrackedAnchors[headTrackedCapturingAnchorIndex].id
               + " pose; measuring both speakers.");
    updateHeadTrackedCaptureGuide();
    startNextMeasurementPass();
}

std::shared_ptr<BrirData> MeasurementComponent::buildRawBrirForHeadTrackedAnchor()
{
    const auto* stagedLeft = stagedMeasurementPasses.getStaged (0);
    const auto* stagedRight = stagedMeasurementPasses.getStaged (1);
    if (stagedLeft == nullptr || stagedRight == nullptr)
        return {};
    auto rawOptions = buildProcessingOptions();
    rawOptions.fdwEnabled = false;
    auto left = BrirMeasurementProcessor::rebuildPassFinalStage (*stagedLeft, rawOptions);
    auto right = BrirMeasurementProcessor::rebuildPassFinalStage (*stagedRight, rawOptions);
    // Bundle assets follow ordinary BRIR export policy, but only the local
    // copies are corrected so Arrival / Preview retains its captured data.
    applyLoadedMicCalibrationToPass (left);
    applyLoadedMicCalibrationToPass (right);
    const auto result = BrirMeasurementProcessor::assembleMeasurement (&left, &right);
    return result.ready ? BrirData::createFromChannels ("Head-tracked BRIR", result.sampleRate, result.finalChannels) : nullptr;
}

void MeasurementComponent::finishHeadTrackedPositionCapture()
{
    if (headTrackedCaptureStage != HeadTrackedCaptureStage::capturingAnchor
        || headTrackedCapturingAnchorIndex >= headTrackedAnchors.size())
        return;

    const auto index = headTrackedCapturingAnchorIndex;
    auto brir = buildRawBrirForHeadTrackedAnchor();
    if (brir == nullptr)
    {
        updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 측정 실패: 해당 위치의 4채널 BRIR이 완성되지 않았습니다."));
        appendLog ("Head Tracking BRIR capture abandoned: incomplete position.");
        runningAction = MeasurementActionType::none;
        activeWorkflow = CaptureWorkflow::none;
        measureSequenceActive = false;
        pendingMeasurementSources.clear();
        abandonHeadTrackedCapture();
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        return;
    }
    headTrackedAnchors[(size_t) index].brir = std::move (brir);
    if (headTrackedTargets[index].canonicalLateralPosition == 0.0)
    {
        if (! stagedMeasurementPasses.commitInto (centerPasses[0], centerPasses[1]))
        {
            updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 측정 실패: 중앙 위치의 측정 결과가 불완전합니다."));
            appendLog ("Head Tracking BRIR capture abandoned: center pass transaction was incomplete.");
            runningAction = MeasurementActionType::none;
            activeWorkflow = CaptureWorkflow::none;
            measureSequenceActive = false;
            pendingMeasurementSources.clear();
            abandonHeadTrackedCapture();
            releaseMeasurementWorkflow();
            setDeviceConfigurationLocked (false);
            return;
        }
    }
    else
        stagedMeasurementPasses.discard();

    pendingMeasurementSources.clear();
    pendingMeasurementSourceIndex = 0;
    ++headTrackedCaptureOrderIndex;
    if (headTrackedCaptureOrderIndex < headTrackedCaptureOrder.size())
    {
        headTrackedCaptureStage = HeadTrackedCaptureStage::awaitingAnchor;
        const auto& nextTarget = headTrackedTargets[headTrackedCaptureOrder[headTrackedCaptureOrderIndex]];
        updateStatus (juce::String::fromUTF8 ("위치 측정 완료. 다음 위치로 이동하세요: ") + describeHeadTrackedTarget (nextTarget)
                      + juce::String::fromUTF8 (" 정면을 바라보고 움직이지 마세요."));
        appendLog ("Head Tracking BRIR position captured; awaiting "
                   + describeHeadTrackedTarget (nextTarget) + ".");
        updateHeadTrackedCaptureGuide();
        return;
    }
    else
    {
        auto bundle = std::make_shared<HeadTrackedBrirBundle>();
        bundle->anchors = headTrackedAnchors;
        bundle->sampleRate = headTrackedAnchors[headTrackedCentreTargetIndex].brir->getSampleRate();
        bundle->numSamples = headTrackedAnchors[headTrackedCentreTargetIndex].brir->getNumSamples();
        bundle->lateralCoordinateSpace =
            headTrackedAnchors[headTrackedCentreTargetIndex].lateralCoordinateSpace;
        bundle->rawLateralSpan = std::abs (headTrackedLeftRawLateralDelta);
        bundle->centerRawLateralCoordinate =
            headTrackedAnchors[headTrackedCentreTargetIndex].rawLateralCoordinate;
        bundle->leftRawLateralDelta = headTrackedLeftRawLateralDelta;
        bundle->leftDirectionSign = headTrackedLeftRawLateralDelta < 0.0 ? -1 : 1;
        bundle->observedRightRawLateralDelta =
            headTrackedAnchors[headTrackedRightTargetIndex].rawLateralCoordinate
                - bundle->centerRawLateralCoordinate;
        bundle->observedRightResidualNormalized =
            bundle->observedRightRawLateralDelta
                * (double) -bundle->leftDirectionSign / bundle->rawLateralSpan
            - 1.0;
        juce::String error;
        if (! HeadTrackedBrirBundleSerializer::validate (*bundle, error))
        {
            updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 측정 검증 실패: ") + error);
            appendLog ("Head Tracking BRIR bundle validation failed: " + error);
            runningAction = MeasurementActionType::none;
            activeWorkflow = CaptureWorkflow::none;
            measureSequenceActive = false;
            abandonHeadTrackedCapture();
            releaseMeasurementWorkflow();
            setDeviceConfigurationLocked (false);
            return;
        }
        if (measurementWorkflowLeaseHeld
            && measurementWorkflowDeviceLifecycleGeneration
                != audioEngine.getAudioDeviceLifecycleGeneration())
        {
            stopActiveAction();
            updateStatus (juce::String::fromUTF8 ("번들을 확정하기 전에 오디오 장치가 바뀌어 머리 추적 BRIR 측정을 중지했습니다."));
            appendLog ("Head Tracking BRIR bundle transaction invalidated by an audio-device lifecycle change before commit.");
            return;
        }
        completedHeadTrackedBundle = std::move (bundle);
        leftPass = std::move (centerPasses[0]);
        rightPass = std::move (centerPasses[1]);
        commitStagedMeasurementRuntimeSnapshots (true, true);
        rebuildProcessedMeasurement();
        headTrackedCaptureStage = HeadTrackedCaptureStage::complete;
        runningAction = MeasurementActionType::none;
        activeWorkflow = CaptureWorkflow::none;
        measureSequenceActive = false;
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        updateStatus (juce::String::fromUTF8 ("9개 위치의 머리 추적 BRIR 번들이 준비됐습니다. 공간 처리에서 사용하려면 .sparcbrir 번들을 내보내세요."));
        appendLog ("Head Tracking BRIR capture complete; center BRIR is shown in Arrival / Preview.");
        updateHeadTrackedCaptureGuide();
        updateResultSelectionControls();
        return;
    }
}

void MeasurementComponent::updateHeadTrackedCaptureGuide()
{
    if (! headTrackingGuidanceLabel.isVisible())
        return;
    juce::String text = juce::String::fromUTF8("9개 위치 / 18회 스윕. 이 측정을 사용하려면 머리 추적을 연결하고 시작하세요.");
    if (headTrackedCaptureStage == HeadTrackedCaptureStage::complete)
        text = "Nine-position bundle ready - select Head Tracking BRIR Bundle (.sparcbrir) to export.";
    else if ((headTrackedCaptureStage == HeadTrackedCaptureStage::awaitingAnchor
              || headTrackedCaptureStage == HeadTrackedCaptureStage::capturingAnchor)
             && headTrackedCaptureOrderIndex < headTrackedCaptureOrder.size())
    {
        const auto& target = headTrackedTargets[headTrackedCaptureOrder[headTrackedCaptureOrderIndex]];
        const auto step = juce::String ((int) headTrackedCaptureOrderIndex + 1) + " of 9";
        const auto quality = target.role == HeadTrackedBrirAnchorRole::validation
            ? juce::String::fromUTF8 (" 품질 확인 위치입니다.")
            : juce::String::fromUTF8 (" 재생용 위치입니다.");
        text = juce::String::fromUTF8 ("단계 ") + step + " - "
             + (headTrackedCaptureStage == HeadTrackedCaptureStage::capturingAnchor
                    ? juce::String::fromUTF8 ("측정 중: ") + describeHeadTrackedTarget (target) + juce::String::fromUTF8 (" (스윕 2회).")
                    : juce::String::fromUTF8 ("이동할 위치: ") + describeHeadTrackedTarget (target)
                      + juce::String::fromUTF8 (", 정면을 바라보고 0.5 s 동안 움직이지 마세요."))
             + quality;
    }
    headTrackingGuidanceLabel.setText (text, juce::dontSendNotification);
}

void MeasurementComponent::startMeasurementPass (int outputChannel)
{
    if (measurementWorkflowLeaseHeld
        && measurementWorkflowDeviceLifecycleGeneration
            != audioEngine.getAudioDeviceLifecycleGeneration())
    {
        stopActiveAction();
        updateStatus (juce::String::fromUTF8 ("측정 사이에 오디오 장치가 바뀌어 중지했습니다."));
        appendLog ("Measurement workflow invalidated by an audio-device lifecycle change before the next pass.");
        return;
    }

    juce::String error;
    if (activeWorkflow == CaptureWorkflow::brirMeasurement)
    {
        const auto anchorIndex = headTrackedCaptureStage == HeadTrackedCaptureStage::capturingAnchor
            && headTrackedCapturingAnchorIndex < headTrackedAnchors.size()
                ? (int) headTrackedCapturingAnchorIndex : -1;
        if (anchorIndex >= 0
            && ! validateHeadTrackedAnchorPose (anchorIndex,
                                                "before " + juce::String (outputChannel == 0 ? "left" : "right") + " speaker sweep",
                                                error))
        {
            abortHeadTrackedCaptureForPoseGuard (error);
            return;
        }
    }
    runningAction = MeasurementActionType::capture;
    const auto callbackGeneration = measurementCallbackGeneration;
    auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice();
    const auto measurementPassIndex =
        activeWorkflow == CaptureWorkflow::micCalibration
            ? 0
            : (int) pendingMeasurementSourceIndex;
    const auto firstPassAfterUserAction =
        measurements::shouldIncludeOperatorSettleForPass (measurementPassIndex);
    const auto armSilenceSamples = measurements::resolveMeasurementArmSilenceSamples (
        activePreparedSweep.definition.sampleRate,
        device != nullptr ? device->getCurrentBufferSizeSamples() : 0,
        firstPassAfterUserAction);
    const auto additionalCaptureTailSamples = 0;
    activeIndependentTimingSequence={};
    std::vector<float> independentPlayback;
    if(audioEngine.measurementMicrophoneId().isNotEmpty())
    {
        auto excitation=measurements::prepareIndependentBinauralSweep(activePreparedSweep);
        if(!excitation)
        {stopActiveAction();updateStatus(juce::String::fromUTF8("독립 마이크 측정 준비 실패: ")+excitation.error);return;}
        activeIndependentTimingSequence=std::move(excitation.timing);
        independentPlayback=std::move(excitation.playback);
        appendLog("Independent stereo ADC: same-speaker pre/target/post markers; one common offline clock map preserves both ears.");
    }
    const auto& playback=independentPlayback.empty()?activePreparedSweep.playbackSignal:independentPlayback;
    if (! audioEngine.startMeasurementCapture (playback,
                                               outputChannel,
                                               additionalCaptureTailSamples,
                                               armSilenceSamples,
                                               (float) (activeWorkflow == CaptureWorkflow::micCalibration
                                                           ? getMicCalibrationPlaybackGainLinear()
                                                           : getPlaybackGainLinear()),
                                               [this, callbackGeneration] (MeasurementCaptureResult result)
                                               {
                                                   handleMeasurementFinished (std::move (result), callbackGeneration);
                                               },
                                               error,
                                               selectedBinauralInputChannels(),
                                               processorIntegrated ? MeasurementSignalRoute::processorInput
                                                                   : MeasurementSignalRoute::deviceOutput,
                                               this))
    {
        updateStatus (error);
        appendLog (error);
        runningAction = MeasurementActionType::none;
        measureSequenceActive = false;
        pendingMeasurementSources.clear();
        pendingMeasurementSourceIndex = 0;
        activeWorkflow = CaptureWorkflow::none;
        abandonHeadTrackedCapture();
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        return;
    }

    setDeviceConfigurationLocked (true);

    if (activeWorkflow == CaptureWorkflow::brirMeasurement)
    {
        auto snapshotEntry = captureProcessorRuntimeSnapshotSidecarEntry ("sweep-start", outputChannel);
        appendProcessorRuntimeSnapshotLog (snapshotEntry,
                                           juce::String (outputChannel == 0 ? "Left sweep start" : "Right sweep start"));
        stagedMeasurementPassRuntimeSnapshots.add (std::move (snapshotEntry));
    }

    if (activeWorkflow == CaptureWorkflow::micCalibration)
    {
        appendLog ("Measuring binaural L/R correction on " + juce::String (outputChannel == 0 ? "left" : "right") + " speaker...");
        appendLog ("Starting binaural L/R correction sweep | sample rate " + juce::String (activePreparedSweep.definition.sampleRate, 1)
                   + " Hz | excitation samples " + juce::String ((int) activePreparedSweep.playbackSignal.size())
                   + " | arm discard samples " + juce::String (armSilenceSamples)
                   + " | settle samples " + juce::String (activePreparedSweep.definition.preRollSamples)
                   + " | tail samples " + juce::String (activePreparedSweep.definition.tailSamples)
                   + " | playback trim " + juce::String (sweepGainSlider.getValue() + micCalibrationExtraPlaybackAttenuationDb, 1) + " dB");
        return;
    }

    appendLog (juce::String (outputChannel == 0 ? "Measuring left speaker sweep..." : "Measuring right speaker sweep..."));
    appendLog ("Starting " + juce::String (outputChannel == 0 ? "left" : "right")
               + " sweep | sample rate " + juce::String (activePreparedSweep.definition.sampleRate, 1)
               + " Hz | excitation samples " + juce::String ((int) activePreparedSweep.playbackSignal.size())
               + " | arm discard samples " + juce::String (armSilenceSamples)
               + " | settle samples " + juce::String (activePreparedSweep.definition.preRollSamples)
               + " | tail samples " + juce::String (activePreparedSweep.definition.tailSamples));
}

void MeasurementComponent::handleMeasurementFinished (MeasurementCaptureResult result, int callbackGeneration)
{
    if (callbackGeneration != measurementCallbackGeneration)
    {
        appendLog ("Ignored stale measurement callback for "
                   + juce::String (result.outputChannel == 0 ? "left" : "right")
                   + " sweep.");
        return;
    }

    appendLog ("Capture finished for " + juce::String (result.outputChannel == 0 ? "left" : "right")
               + " sweep | sample rate " + juce::String (result.sampleRate, 1) + " Hz");

    if (activeWorkflow == CaptureWorkflow::brirMeasurement)
    {
        auto snapshotEntry = captureProcessorRuntimeSnapshotSidecarEntry ("sweep-finish", result.outputChannel);
        appendProcessorRuntimeSnapshotLog (snapshotEntry,
                                           juce::String (result.outputChannel == 0 ? "Left sweep finish" : "Right sweep finish"));
        stagedMeasurementPassRuntimeSnapshots.add (std::move (snapshotEntry));
    }

    logCaptureDiagnostics (result);

    // The callback may already have sanitised invalid samples. Inspect the
    // capture flags before analysis can lose their provenance.
    if (result.error.isEmpty())
        result.error = measurement_ui::captureQualityProblem (result);

    if (! result.succeeded())
    {
        runningAction = MeasurementActionType::none;
        measureSequenceActive = false;
        pendingMeasurementSources.clear();
        pendingMeasurementSourceIndex = 0;
        activeWorkflow = CaptureWorkflow::none;
        abandonHeadTrackedCapture();
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        const auto message = result.error.isNotEmpty()
            ? result.error
            : juce::String (juce::String::fromUTF8 ("녹음된 입력 버퍼가 불완전하거나 구조가 유효하지 않습니다."));
        updateStatus (juce::String::fromUTF8 ("측정 실패: ")
                      + measurement_ui::captureQualityPresentation (result, message));
        appendLog ("Measurement failed: " + message);
        updateSummary();
        updatePreview();
        return;
    }

    if (activeWorkflow == CaptureWorkflow::brirMeasurement)
    {
        const auto anchorIndex = headTrackedCaptureStage == HeadTrackedCaptureStage::capturingAnchor
            && headTrackedCapturingAnchorIndex < headTrackedAnchors.size()
                ? (int) headTrackedCapturingAnchorIndex : -1;
        juce::String poseError;
        if (anchorIndex >= 0
            && ! validateHeadTrackedAnchorPose (anchorIndex,
                                                "after " + juce::String (result.outputChannel == 0 ? "left" : "right") + " speaker sweep",
                                                poseError))
        {
            abortHeadTrackedCaptureForPoseGuard (poseError);
            return;
        }
    }

    if (! audioEngine.beginMeasurementPostProcessing (this))
    {
        runningAction = MeasurementActionType::none;
        measureSequenceActive = false;
        pendingMeasurementSources.clear();
        pendingMeasurementSourceIndex = 0;
        activeWorkflow = CaptureWorkflow::none;
        abandonHeadTrackedCapture();
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        updateStatus (juce::String::fromUTF8 ("다른 측정이 진행 중이어서 분석을 시작하지 못했습니다."));
        appendLog ("Measurement analysis ownership was unavailable.");
        return;
    }
    measurementAnalysisInFlight = true;
    updateStatus (juce::String::fromUTF8 ("분석 중: ")
                  + juce::String (result.outputChannel == 0 ? "left" : "right")
                  + juce::String::fromUTF8 (" 측정..."));
    measurementAnalysisPool.addJob (
        new MeasurementPassAnalysisJob (
            juce::Component::SafePointer<MeasurementComponent> (this),
            callbackGeneration,
            activeWorkflow,
            std::move (result),
            activePreparedSweep,
            buildProcessingOptions(),
            activeIndependentTimingSequence),
        true);
}

void MeasurementComponent::handleMeasurementAnalysisFinished (
    MeasurementPassAnalysisResult analysed,
    CaptureWorkflow workflow,
    int callbackGeneration)
{
    if (callbackGeneration != measurementCallbackGeneration
        || workflow != activeWorkflow)
        return;

    audioEngine.endMeasurementPostProcessing (this);
    measurementAnalysisInFlight = false;
    auto processed = std::move (analysed.pass);
    processed.captureInputChannels = analysed.inputChannels;
    lastInputAnalysisFailure = processed.available ? juce::String() : juce::String::fromUTF8 ("분석 실패: ") + processed.error;
    if (! processed.available)
    {
        runningAction = MeasurementActionType::none;
        measureSequenceActive = false;
        pendingMeasurementSources.clear();
        pendingMeasurementSourceIndex = 0;
        activeWorkflow = CaptureWorkflow::none;
        abandonHeadTrackedCapture();
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        const auto message = processed.error.isNotEmpty()
            ? processed.error
            : juce::String (juce::String::fromUTF8 ("측정 응답 처리에 실패했습니다."));
        updateStatus (juce::String::fromUTF8 ("측정 실패: ") + message);
        appendLog ("Measurement pass processing failed: " + message);
        updateSummary();
        updatePreview();
        return;
    }

    if (workflow == CaptureWorkflow::micCalibration)
    {
        micCalibrationPass = std::move (processed);
        logPassDiagnostics (micCalibrationPass, "Binaural L/R correction");
        loadedMicCalibration = MicCalibrationData::createFromChannels ("Measured Binaural L/R Correction",
                                                                       micCalibrationPass.sampleRate,
                                                                       micCalibrationPass.finalResponses);
        loadedMicCalibrationCompensation = deriveMicCalibrationCompensation (*loadedMicCalibration);
        microphoneCorrectionNeedsReload = false;
        const auto micCalibrationUsable = ! micCalibrationPass.anyFinalNearZero
                                       && loadedMicCalibrationCompensation.valid;
        applyMicCalibrationToggle.setToggleState (micCalibrationUsable, juce::dontSendNotification);
        refreshMicCalibrationApplyToggle();
        runningAction = MeasurementActionType::none;
        activeWorkflow = CaptureWorkflow::none;
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        if (micCalibrationUsable)
        {
            updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정 측정을 완료했습니다. 확인하거나 내보낸 뒤 양 귀 측정에 사용하세요."));
            appendLog ("Binaural L/R correction capture complete.");
        }
        else
        {
            updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 측정했지만 보정값이 불안정합니다. 사용 전에 기록을 확인하세요."));
            appendLog ("Binaural L/R correction compensation is unreliable and was not enabled automatically.");
        }
        appendLog (describeMicCalibrationCompensation (loadedMicCalibrationCompensation));
        rebuildProcessedMeasurement();
        updateSummary();
        updatePreview();
        return;
    }

    const auto leftOutput = analysed.outputChannel == 0;
    appendLog (leftOutput ? "Left deconvolution finished." : "Right deconvolution finished.");
    logPassDiagnostics (processed, leftOutput ? "Left" : "Right");
    if (! stagedMeasurementPasses.stage (analysed.outputChannel, std::move (processed)))
    {
        runningAction = MeasurementActionType::none;
        measureSequenceActive = false;
        pendingMeasurementSources.clear();
        pendingMeasurementSourceIndex = 0;
        activeWorkflow = CaptureWorkflow::none;
        abandonHeadTrackedCapture();
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        updateStatus (juce::String::fromUTF8 ("측정 실패: 분석 결과가 현재 측정에 속하지 않습니다."));
        appendLog ("Measurement pass transaction rejected an unexpected analyzed pass; previous results were preserved.");
        updateSummary();
        updatePreview();
        return;
    }

    ++pendingMeasurementSourceIndex;
    startNextMeasurementPass();
}

void MeasurementComponent::rebuildProcessedMeasurement (bool rebuildLeft, bool rebuildRight)
{
    if (rebuildLeft && leftPass.available)
        leftPass = BrirMeasurementProcessor::rebuildPassFinalStage (leftPass, buildProcessingOptions());
    if (rebuildRight && rightPass.available)
        rightPass = BrirMeasurementProcessor::rebuildPassFinalStage (rightPass, buildProcessingOptions());
    if (rebuildLeft && leftPass.available)
        applyLoadedMicCalibrationToPass (leftPass);
    if (rebuildRight && rightPass.available)
        applyLoadedMicCalibrationToPass (rightPass);

    assembledResult = BrirMeasurementProcessor::assembleMeasurement (leftPass.available ? &leftPass : nullptr,
                                                                 rightPass.available ? &rightPass : nullptr);
    rebuildBinauralResultSet();
    if (assembledResult.ready)
    {
        processedMeasurement = BrirData::createFromChannels ("Recorded BRIR", assembledResult.sampleRate, assembledResult.finalChannels);
        appendLog ("Final BRIR assembled.");
        logFinalDiagnostics (assembledResult);
        updateSanityReport (assembledResult);
    }
    else
    {
        processedMeasurement.reset();
        latestSanityReport = {};
        latestSanitySummary.clear();
    }

    updatePreview();
    updateSummary();
}

void MeasurementComponent::rebuildBinauralResultSet()
{
    ++resultSelectionRevision;
    const auto replacePass = [this] (int processorInput, const auto& pass)
    {
        if (! pass.available)
            return;

        const auto target = measurements::MeasurementTargetKey {
            measurements::MeasurementTargetDomain::processorInput,
            processorInput
        };
        const auto firstReceiver = measurements::MeasurementReceiverRole::leftEar;
        const auto secondReceiver = measurements::MeasurementReceiverRole::rightEar;
        std::vector<measurements::MeasurementPath> paths;
        paths.reserve (2);
        const auto makePath = [this, &target, &pass, processorInput] (
            measurements::MeasurementReceiverRole receiver,
            int capturedChannel,
            juce::String label)
        {
            measurements::MeasurementPath path;
            path.key = { target, receiver };
            path.stableLabel = std::move (label);
            path.sampleRate = pass.sampleRate;
            path.playbackOutputChannel = processorInput;
            path.physicalMicChannel = pass.captureInputChannels[(size_t) capturedChannel];
            path.impulseSamples = pass.finalResponses[(size_t) capturedChannel];
            if (! path.impulseSamples.empty())
                path.validatedDirectPeakSample = juce::jlimit (
                    0,
                    (int) path.impulseSamples.size() - 1,
                    pass.directPeakSample - pass.cropStartSample);
            if (const auto* existing = resultSet.findPath (path.key))
            {
                path.impulseWindow = existing->impulseWindow;
                path.visible = existing->visible;
                path.selectedForExport = existing->selectedForExport;
            }
            return path;
        };
        paths.push_back (makePath (firstReceiver, 0,
                                  processorInput == 0 ? "L-L" : "R-L"));
        paths.push_back (makePath (secondReceiver, 1,
                                  processorInput == 0 ? "L-R" : "R-R"));
        juce::String error;
        if (! resultSet.replaceTarget (target, std::move (paths), error))
            appendLog ("Measurement result catalog update failed: " + error);
    };

    replacePass (0, leftPass);
    replacePass (1, rightPass);
    updateResultSelectionControls();
}

void MeasurementComponent::showPathSelectionMenu (bool exportSelection, juce::Component& target)
{
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        measurement_ui::dismissMeasurementPathSelectionMenu (target);
        updateStatus (juce::String::fromUTF8 ("측정 중에는 경로 선택을 바꿀 수 없습니다."));
        return;
    }

    const auto menuGeneration = measurementCallbackGeneration;
    const auto menuSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    const auto menuSelectionRevision = resultSelectionRevision;
    std::vector<measurement_ui::MeasurementPathSelectionItem> items;
    for (const auto& path : resultSet.pathsInDisplayOrder())
        items.push_back ({ path.key, path.stableLabel,
                           exportSelection ? path.selectedForExport : path.visible });
    measurement_ui::showMeasurementPathSelectionMenu (
        target, std::move (items),
        [safeThis = juce::Component::SafePointer<MeasurementComponent> (this),
         exportSelection, menuGeneration, menuSessionGeneration, menuSelectionRevision] (
            const std::vector<measurements::MeasurementPathKey>& keys, bool selected)
        {
            if (safeThis == nullptr)
                return;
            if (safeThis->deviceConfigurationLocked || safeThis->isMeasurementWorkActive()
                || safeThis->measurementCallbackGeneration != menuGeneration
                || safeThis->audioEngine.getMeasurementSessionGeneration() != menuSessionGeneration
                || safeThis->resultSelectionRevision != menuSelectionRevision)
            {
                safeThis->updateStatus (juce::String::fromUTF8 ("측정이 진행 중이거나 상태가 갱신되어 경로 선택을 바꾸지 않았습니다."));
                return;
            }
            auto changed = false;
            for (const auto& key : keys)
                if (auto* path = safeThis->resultSet.findPath (key))
                {
                    auto& flag = exportSelection ? path->selectedForExport : path->visible;
                    if (flag == selected)
                        continue;
                    flag = selected;
                    changed = true;
                    if (! exportSelection)
                    {
                        const auto stableId = measurements::measurementPathStableId (key);
                        safeThis->previewPlot->setSeriesVisible (stableId, selected);
                        if (keys.size() == 1)
                        {
                            safeThis->selectedPlotPathId = stableId;
                            safeThis->previewPlot->setSelectedSeriesId (stableId);
                        }
                    }
                }
            if (changed)
                ++safeThis->resultSelectionRevision;
            safeThis->updateResultSelectionControls();
        });
}

void MeasurementComponent::updateResultSelectionControls()
{
    std::vector<measurement_ui::MeasurementPathSelectionItem> shownPaths, exportedPaths;
    auto selectedCount = 0;
    for (const auto& path : resultSet.pathsInDisplayOrder())
    {
        shownPaths.push_back ({ path.key, path.stableLabel, path.visible });
        exportedPaths.push_back ({ path.key, path.stableLabel, path.selectedForExport });
        selectedCount += path.selectedForExport ? 1 : 0;
    }
    resultsControls.setPathSummaries (
        measurement_ui::describeMeasurementPathSelection (shownPaths),
        measurement_ui::describeMeasurementPathSelection (exportedPaths));
    resultsControls.setAvailability (deviceConfigurationLocked || isMeasurementWorkActive(),
                                     (int) exportedPaths.size(), selectedCount, assembledResult.ready,
                                     completedHeadTrackedBundle != nullptr);
}

bool MeasurementComponent::canExportMeasurementResult (measurement_ui::MeasurementExportFormat format) const
{
    if (deviceConfigurationLocked || isMeasurementWorkActive()) return false;
    if (isOmnidirectionalMode())
        return format == measurement_ui::MeasurementExportFormat::measurementSet
            && omnidirectionalComponent != nullptr && omnidirectionalComponent->canExportSelectedPaths();
    if (format == measurement_ui::MeasurementExportFormat::brir4Channel && microphoneCorrectionNeedsReload) return false;
    const auto& paths = resultSet.pathsInDisplayOrder();
    const auto selectedCount = (int) std::count_if (paths.begin(), paths.end(), [] (const auto& path) { return path.selectedForExport; });
    return measurement_ui::MeasurementExportAvailability::evaluate (format, false,
        (int) paths.size(), selectedCount, assembledResult.ready, completedHeadTrackedBundle != nullptr).enabled;
}

void MeasurementComponent::exportMeasurementResult (measurement_ui::MeasurementExportFormat format)
{
    if (isOmnidirectionalMode())
    {
        if (format == measurement_ui::MeasurementExportFormat::measurementSet && omnidirectionalComponent != nullptr)
            omnidirectionalComponent->exportSelectedPaths();
        else updateStatus (juce::String::fromUTF8 ("무지향 측정은 선택한 응답을 WAV와 JSON 메타데이터로 내보냅니다. BRIR 내보내기는 양귀 측정에서 선택하세요."));
        return;
    }
    const auto& paths = resultSet.pathsInDisplayOrder();
    const auto selectedCount = (int) std::count_if (paths.begin(), paths.end(), [] (const auto& path) { return path.selectedForExport; });
    const auto availability = measurement_ui::MeasurementExportAvailability::evaluate (
        format, deviceConfigurationLocked || isMeasurementWorkActive(),
        (int) paths.size(), selectedCount, assembledResult.ready, completedHeadTrackedBundle != nullptr);
    if (! availability.enabled)
    {
        updateStatus (availability.message);
        updateResultSelectionControls();
        return;
    }
    if (format == measurement_ui::MeasurementExportFormat::brir4Channel) exportMeasurement();
    else if (format == measurement_ui::MeasurementExportFormat::headTrackedBrirBundle) exportHeadTrackedBrirBundle();
    else exportSelectedMeasurementSet();
}

void MeasurementComponent::exportSelectedMeasurementSet()
{
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("측정 중에는 경로를 내보낼 수 없습니다."));
        return;
    }

    if (! resultSet.hasSelectedPaths())
    {
        updateStatus (juce::String::fromUTF8 ("내보낼 측정 경로를 하나 이상 선택하세요."));
        return;
    }

    const auto timestamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    const auto initialFile = appStateStore.getSharedBrirDirectory()
        .getChildFile ("measurement-set-" + timestamp + ".wav");
    const auto exportSnapshot = std::make_shared<measurements::MeasurementResultSet> (resultSet);
    const auto exportGeneration = measurementCallbackGeneration;
    const auto exportSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    fileChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8("선택한 측정 경로 내보내기"), initialFile, "*.wav");
    fileChooser->launchAsync (juce::FileBrowserComponent::saveMode
                              | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
                              [safeThis = juce::Component::SafePointer<MeasurementComponent> (this),
                               exportSnapshot,
                               exportGeneration,
                               exportSessionGeneration] (const juce::FileChooser& chooser)
                              {
                                  if (safeThis == nullptr)
                                      return;
                                  const auto file = normaliseWavExportTarget (chooser.getResult());
                                  if (file == juce::File())
                                      return;
                                  if (safeThis->deviceConfigurationLocked
                                      || safeThis->isMeasurementWorkActive()
                                      || safeThis->measurementCallbackGeneration != exportGeneration
                                      || safeThis->audioEngine.getMeasurementSessionGeneration() != exportSessionGeneration)
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 선택한 경로를 내보내지 않았습니다."));
                                      return;
                                  }

                                  safeThis->startSelectedMeasurementExport (exportSnapshot, file);
                              });
}

bool MeasurementComponent::startSelectedMeasurementExport (
    std::shared_ptr<const measurements::MeasurementResultSet> snapshot, const juce::File& file)
{
    if (! snapshot || ! snapshot->hasSelectedPaths() || file == juce::File())
    {
        updateStatus (juce::String::fromUTF8 ("저장할 측정 경로와 저장 위치를 먼저 선택하세요."));
        return false;
    }
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("다른 측정이나 저장이 진행 중이면 선택한 응답을 저장할 수 없습니다."));
        return false;
    }
    const auto lease = std::make_shared<int> (0);
    if (! audioEngine.beginMeasurementWorkflow (lease.get()))
    {
        updateStatus (juce::String::fromUTF8 ("다른 측정이 오디오를 사용 중입니다. 해당 측정을 완료하거나 취소한 뒤 저장하세요."));
        return false;
    }
    selectedExportLease = lease;
    selectedExportInFlight = true;
    const auto operation = ++selectedExportOperationId;
    const auto sessionGeneration = audioEngine.getMeasurementSessionGeneration();
    const auto sourceGeneration = measurementCallbackGeneration;
    const auto selectionRevision = resultSelectionRevision;
    setDeviceConfigurationLocked (true);
    updateStatus (juce::String::fromUTF8 ("선택한 측정 응답과 해당 JSON 메타데이터를 저장하는 중..."));
    selectedExportPool.addJob (new measurement_ui::MeasurementExportJob (
        std::move (snapshot), file, {},
        [safeThis = juce::Component::SafePointer<MeasurementComponent> (this), operation, lease,
         sessionGeneration, sourceGeneration, selectionRevision] (measurement_ui::MeasurementExportResult result)
        {
            if (safeThis == nullptr || ! safeThis->selectedExportInFlight
                || safeThis->selectedExportOperationId != operation) return;
            const bool ownsLease = safeThis->audioEngine.isMeasurementWorkflowOwnedBy (lease.get());
            const bool current = ownsLease
                && safeThis->audioEngine.getMeasurementSessionGeneration() == sessionGeneration
                && safeThis->measurementCallbackGeneration == sourceGeneration
                && safeThis->resultSelectionRevision == selectionRevision;
            safeThis->selectedExportInFlight = false;
            if (ownsLease) safeThis->audioEngine.endMeasurementWorkflow (lease.get());
            safeThis->selectedExportLease.reset();
            safeThis->setDeviceConfigurationLocked (safeThis->isMeasurementWorkActive());
            safeThis->updateResultSelectionControls();
            if (! current) return;
            safeThis->updateStatus (result.succeeded
                ? juce::String::fromUTF8 ("선택한 응답과 해당 JSON 메타데이터를 저장했습니다. 필터는 적용되지 않았습니다.")
                : juce::String::fromUTF8 ("선택 항목 내보내기 실패: ") + result.error);
            safeThis->appendLog (result.succeeded ? "Selected measurement set saved: " + result.target.getFullPathName()
                                                 : "Selected export failed: " + result.error);
        }), true);
    return true;
}

void MeasurementComponent::applyLoadedMicCalibrationToPass (BrirMeasurementProcessor::MeasurementPassResult& pass)
{
    if (! pass.available || loadedMicCalibration == nullptr || ! applyMicCalibrationToggle.getToggleState())
        return;

    if (! loadedMicCalibrationCompensation.valid)
    {
        appendLog ("Binaural L/R correction was loaded but compensation is not valid. Capture uses uncorrected responses.");
        return;
    }

    if (std::abs (loadedMicCalibration->getSampleRate() - pass.sampleRate) > 1.0)
    {
        appendLog ("Binaural L/R correction sample rate mismatch. Capture uses uncorrected responses for this pass.");
        return;
    }

    if (! applyMicCalibrationCompensation (pass.finalResponses, loadedMicCalibrationCompensation))
    {
        appendLog ("Binaural L/R correction application failed validation. Capture uses uncorrected responses for this pass.");
        return;
    }

    pass.anyFinalNearZero = false;
    for (int channel = 0; channel < 2; ++channel)
    {
        pass.finalDiagnostics[(size_t) channel].peakAbs = peakAbsOf (pass.finalResponses[(size_t) channel]);
        pass.finalDiagnostics[(size_t) channel].rmsLinear = rmsOf (pass.finalResponses[(size_t) channel]);
        pass.anyFinalNearZero = pass.anyFinalNearZero || pass.finalDiagnostics[(size_t) channel].isNearZero();
    }
}

void MeasurementComponent::updateSummary()
{
    updateResultSelectionControls();
    juce::String text { "BRIR" };
    if (assembledResult.ready)
    {
        text << juce::String::fromUTF8 ("\n준비됨 | 4 ch");
        if (std::isfinite (assembledResult.sampleRate) && assembledResult.sampleRate > 0.0)
            text << " | " << juce::String (assembledResult.sampleRate, 0) << " Hz";
        if (! assembledResult.finalChannels[0].empty())
            text << " | " << juce::String ((juce::int64) assembledResult.finalChannels[0].size()) << " samples";
        text << juce::String::fromUTF8 ("\n순서 FLL, FLR, FRL, FRR");
    }
    else
    {
        text << "\nL " << (leftPass.available ? juce::String::fromUTF8 ("준비됨") : juce::String::fromUTF8 ("대기 중"))
             << " | R " << (rightPass.available ? juce::String::fromUTF8 ("준비됨") : juce::String::fromUTF8 ("대기 중"));
    }
    if (latestSanitySummary.isNotEmpty())
        text << "\n" << latestSanitySummary;
    if (loadedMicCalibration != nullptr)
    {
        text << juce::String::fromUTF8 ("\nL/R 보정: ")
             << (! loadedMicCalibrationCompensation.valid ? juce::String::fromUTF8 ("사용 불가")
                 : applyMicCalibrationToggle.getToggleState() ? juce::String::fromUTF8 ("켜짐") : juce::String::fromUTF8 ("꺼짐"));
    }
    else if (micCalibrationPass.available)
        text << juce::String::fromUTF8 ("\nL/R 보정: 측정 완료, 내보내기 가능");
    else
        text << juce::String::fromUTF8 ("\nL/R 보정: 없음");

    brirPreviewSummary = std::move (text);
    updateMicCalibrationStatus();
    refreshPreviewInformationText();
    updateWorkflowSummary();
}

void MeasurementComponent::updateMicCalibrationStatus()
{
    const auto correctionActive = (runningAction == MeasurementActionType::capture
                                   || measurementAnalysisInFlight)
                               && activeWorkflow == CaptureWorkflow::micCalibration;
    juce::String status;
    if (correctionActive)
    {
        status = juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 측정 중입니다. 보정 설정은 잠겨 있습니다.");
    }
    else
    {
        if (microphoneCorrectionNeedsReload)
        {
            status = juce::String::fromUTF8 ("마이크 입력 역할이 바뀌었습니다. 현재 순서의 보정을 다시 불러오거나 측정하세요. 기존 응답의 처리는 유지됩니다.");
        }
        else if (loadedMicCalibration != nullptr)
        {
            status = ! loadedMicCalibrationCompensation.valid
                ? juce::String::fromUTF8 ("불러온 보정을 사용할 수 없습니다. 불러오기에서 교체하거나 지우세요.")
                : applyMicCalibrationToggle.getToggleState()
                    ? juce::String::fromUTF8 ("불러온 보정을 측정 결과에 적용합니다.")
                    : juce::String::fromUTF8 ("불러온 보정이 꺼져 있습니다. 보정 사용을 켜면 적용됩니다.");
        }
        else if (micCalibrationPass.available)
        {
            status = juce::String::fromUTF8 ("측정한 보정을 내보낼 수 있습니다.");
        }
        else
        {
            status = juce::String::fromUTF8 ("양 귀 마이크 L/R 차이 보정을 측정할 준비가 됐습니다.");
        }

        if (measurementSourceBox.getSelectedId() == 1)
        {
            const juce::String sourceRequirement { juce::String::fromUTF8 ("마이크 보정은 재생 입력 L 또는 R 중 하나만 선택해야 합니다.") };
            status = loadedMicCalibration != nullptr || micCalibrationPass.available
                ? sourceRequirement + "\n" + status : sourceRequirement;
        }
    }

    micCalibrationStatusLabel.setText (status, juce::dontSendNotification);
    micCalibrationStatusLabel.setTooltip (status);
}

void MeasurementComponent::refreshPreviewInformationText()
{
    auto text = arrivalPreviewSummary;
    if (text.isNotEmpty() && brirPreviewSummary.isNotEmpty())
        text << "\n\n";
    text << brirPreviewSummary;
    itdGuideLabel.setText (text, juce::dontSendNotification);
}

void MeasurementComponent::updateStatus (const juce::String& message)
{
    statusLabel.setText (message, juce::dontSendNotification);
    if(studioMode())studioStatus.setText(message,juce::dontSendNotification);
    statusLabel.setTooltip (message);
    updateWorkflowSummary();
}

void MeasurementComponent::appendLog (const juce::String& message)
{
    const auto stamp = "[" + juce::Time::getCurrentTime().formatted ("%H:%M:%S") + "] ";
    const auto line = stamp + message;
    terminalLines.add (line);
    while (terminalLines.size() > 400)
        terminalLines.remove (0);
    ui::setStyledEditorText (terminalEditor, terminalLines.joinIntoString ("\n"), juce::FontOptions (16.0f));
    terminalEditor.moveCaretToEnd();
    if (measurementDevicePanel != nullptr)
        measurementDevicePanel->appendMeasurementLogLine (line);
}

void MeasurementComponent::logCaptureDiagnostics (const MeasurementCaptureResult& result)
{
    appendLog ("Capture diagnostics | samples " + juce::String (result.capturedSamples)
               + " | arm discarded " + juce::String (result.armedDiscardedSamples)
               + " samples"
               + (result.armedDiscardedSamples > 0
                    ? juce::String (" peak L/R ") + juce::String (toDbFs (result.armedPeakAbs[0]), 1)
                        + "/" + juce::String (toDbFs (result.armedPeakAbs[1]), 1) + " dBFS"
                    : juce::String())
               + (result.armedNonFiniteInputSamples[0] > 0 || result.armedNonFiniteInputSamples[1] > 0
                    ? juce::String (" arm non-finite ") + juce::String (result.armedNonFiniteInputSamples[0])
                        + "/" + juce::String (result.armedNonFiniteInputSamples[1])
                    : juce::String())
               + " | input L peak " + juce::String (toDbFs (result.peakAbs[0]), 1)
               + " dBFS rms " + fmtDb (result.rmsLinear[0])
               + (result.clipLatched[0] ? " clipped/near-FS" : "")
               + (result.nonFiniteInputSamples[0] > 0 ? " non-finite " + juce::String (result.nonFiniteInputSamples[0]) : "")
               + " | input R peak " + juce::String (toDbFs (result.peakAbs[1]), 1)
               + " dBFS rms " + fmtDb (result.rmsLinear[1])
               + (result.clipLatched[1] ? " clipped/near-FS" : "")
               + (result.nonFiniteInputSamples[1] > 0 ? " non-finite " + juce::String (result.nonFiniteInputSamples[1]) : ""));
}

void MeasurementComponent::logPassDiagnostics (const BrirMeasurementProcessor::MeasurementPassResult& pass, const juce::String& passName)
{
    if (! pass.available)
    {
        appendLog (passName + " pass is unavailable"
                   + (pass.error.isNotEmpty() ? ": " + pass.error : "."));
        return;
    }

    for (int channel = 0; channel < 2; ++channel)
    {
        appendLog (passName + " pass raw " + juce::String (channel == 0 ? "L" : "R")
                   + " | peak " + juce::String (toDbFs (pass.rawDiagnostics[(size_t) channel].peakAbs), 1)
                   + " dBFS | rms " + fmtDb (pass.rawDiagnostics[(size_t) channel].rmsLinear)
                   + " | deconvolved peak " + juce::String (pass.deconvolvedDiagnostics[(size_t) channel].peakAbs, 6)
                   + (pass.deconvolvedDiagnostics[(size_t) channel].isNearZero() ? " | near-zero" : ""));
    }

    appendLog("Excitation level removed from IR: "+juce::String(20*std::log10(pass.appliedExcitationGainLinear),2)+" dB; raw recording unchanged.");
    appendLog (passName + " pass direct peak sample: " + juce::String (pass.directPeakSample)
               + (pass.directPeakUsedExpectedWindow ? " (expected-window)" : " (global/fallback)")
               + " | global " + juce::String (pass.globalDirectPeakSample)
               + " | expected-window " + juce::String (pass.expectedWindowDirectPeakSample)
               + " | expected/global " + juce::String (pass.expectedWindowDirectPeakRelativeDb, 1) + " dB");
    appendLog (passName + " pass crop start sample: " + juce::String (pass.cropStartSample));
    appendLog (passName + " final window centers | L " + juce::String (pass.finalWindowCenterSamples[0])
               + " | R " + juce::String (pass.finalWindowCenterSamples[1]));

    for (int warningIndex = 0; warningIndex < pass.warnings.size(); ++warningIndex)
        appendLog ("Warning: " + passName + " pass " + pass.warnings[warningIndex]);
}

void MeasurementComponent::logFinalDiagnostics (const BrirMeasurementProcessor::MeasurementProcessingResult& result)
{
    static constexpr const char* names[] { "FLL", "FLR", "FRL", "FRR" };
    for (int i = 0; i < 4; ++i)
    {
        appendLog (juce::String ("Final ") + names[i] + " | peak " + juce::String (result.finalDiagnostics[(size_t) i].peakAbs, 6)
                   + " | rms " + fmtDb (result.finalDiagnostics[(size_t) i].rmsLinear));

        const auto prePeak = findStrongPrePeak (result.finalChannels[(size_t) i], 16, 0.5f);
        if (prePeak.detected)
        {
            const auto leadSamples = prePeak.mainPeakSample - prePeak.prePeakSample;
            const auto leadUs = std::isfinite (result.sampleRate) && result.sampleRate > 0.0
                ? 1000000.0 * (double) leadSamples / result.sampleRate
                : 0.0;
            const auto relativeDb = juce::Decibels::gainToDecibels (prePeak.prePeakAbs / juce::jmax (prePeak.mainPeakAbs, 1.0e-9f), -180.0f);
            appendLog (juce::String ("Warning: Final ") + names[i]
                       + " has a strong pre-peak lobe "
                       + juce::String (leadSamples) + " samples / "
                       + juce::String (leadUs, 1) + " us before the main peak"
                       + " (" + juce::String (relativeDb, 1) + " dB relative)."
                       + " This usually indicates sweep distortion, a secondary early path, or a bad capture alignment candidate.");
        }
    }

    if (result.anyNearZero)
        appendLog ("Warning: final BRIR contains near-zero channels.");
}

void MeasurementComponent::updateSanityReport (const BrirMeasurementProcessor::MeasurementProcessingResult& result)
{
    latestSanityReport = {};
    latestSanitySummary.clear();

    if (! result.ready)
        return;

    BrirSanityOptions options;
    options.expectedSamples = buildProcessingOptions().outputLength;
    options.expectedSampleRate = result.sampleRate;
    options.expectedDirectPeakSample = buildProcessingOptions().preRollSamples;
    latestSanityReport = analyseBrirSanity (result.finalChannels, result.sampleRate, options);
    latestSanitySummary = latestSanityReport.oneLineSummary();
    appendLog (latestSanityReport.toLogString());
}

void MeasurementComponent::updatePreview()
{
    validateInlineFeatureEditor();
    const auto stage = getSelectedPreviewStage();
    auto previewChannels = buildPreviewChannels (stage);
    const auto previewGain = calculateAnalysisPreviewGain (previewChannels);
    // The plot takes ownership of these buffers below. Inspect arrival timing
    // before that transfer so Deconvolved IR does not analyse moved-from data.
    if (stage == PreviewStage::rawRecording)
    {
        arrivalPreviewSummary = juce::String::fromUTF8 ("도달 시간 / ITD\n피크 기준 정렬은 디컨볼루션 IR 또는 최종 BRIR에서 확인하세요.");
        refreshPreviewInformationText();
    }
    else
        updateItdGuide (previewChannels, stage);
    static const std::array<juce::Colour, 4> colours {
        juce::Colour (0xff1f5f86), juce::Colour (0xff57a6cf),
        juce::Colour (0xffa83c35), juce::Colour (0xffdf8178)
    };
    static const std::array<const char*, 4> names { "L-L", "L-R", "R-R", "R-L" };
    const std::array<int, 4> displayOrder { 0, 1, 3, 2 };
    std::vector<measurement_ui::MeasurementPlotSeries> series;
    series.reserve (4);
    const std::array<measurements::MeasurementPathKey, 4> resultKeys {
        measurements::MeasurementPathKey { { measurements::MeasurementTargetDomain::processorInput, 0 }, measurements::MeasurementReceiverRole::leftEar },
        measurements::MeasurementPathKey { { measurements::MeasurementTargetDomain::processorInput, 0 }, measurements::MeasurementReceiverRole::rightEar },
        measurements::MeasurementPathKey { { measurements::MeasurementTargetDomain::processorInput, 1 }, measurements::MeasurementReceiverRole::rightEar },
        measurements::MeasurementPathKey { { measurements::MeasurementTargetDomain::processorInput, 1 }, measurements::MeasurementReceiverRole::leftEar }
    };
    if (selectedPlotPathId.isEmpty())
        selectedPlotPathId = measurements::measurementPathStableId (resultKeys[0]);
    for (size_t index = 0; index < displayOrder.size(); ++index)
    {
        const auto source = (size_t) displayOrder[index];
        const auto* path = resultSet.findPath (resultKeys[index]);
        const auto visible = path == nullptr || path->visible;
        if (path != nullptr)
        {
            if (stage == PreviewStage::finalBrir)
            {
                auto built = measurement_ui::buildMeasurementPathPlotSeries (
                    *path,
                    { names[index],
                      colours[index],
                      measurements::measurementPathStableId (resultKeys[index]) == selectedPlotPathId,
                      false });
                series.push_back (std::move (built.series));
                continue;
            }
        }

        measurement_ui::MeasurementPlotSeries item;
        item.name = names[index];
        item.stableId = measurements::measurementPathStableId (resultKeys[index]);
        item.colour = colours[index];
        item.impulse = std::move (previewChannels[source]);
        item.visible = visible;
        item.selected = item.stableId == selectedPlotPathId;
        if (stage == PreviewStage::deconvolvedIr)
        {
            const auto& pass = index < 2 ? leftPass : rightPass;
            if (pass.available && pass.directPeakSample >= 0)
                item.directPeakSample = pass.directPeakSample;
        }
        series.push_back (std::move (item));
    }
    const auto sampleRate = std::isfinite (assembledResult.sampleRate) && assembledResult.sampleRate > 0.0
        ? assembledResult.sampleRate : activePreparedSweep.definition.sampleRate;
    measurement_ui::MeasurementResultPlotPresentation presentation;
    presentation.requestedFrequencyRangeHz = {
        sweepStartSlider.getValue(),
        juce::jmax (sweepStartSlider.getValue() + 1.0,
                    juce::jmin (sweepEndSlider.getValue(),
                                measurements::maximumMeasurementEndHz (sampleRate)))
    };
    presentation.sharedGainLinear = previewGain;
    previewPlot->setPlotInput (std::move (series), sampleRate, presentation);
    previewPlot->setMode (
        measurement_ui::MeasurementResultPlotComponent::modeFromComboId (
            previewModeBox.getSelectedId()));
    previewPlot->setMagnitudeSmoothing (smoothingModeFromComboId (smoothingBox.getSelectedId()));
    impulseWindowButton.setEnabled (
        stage == PreviewStage::finalBrir
        && ! resultSet.pathsInDisplayOrder().empty()
        && runningAction == MeasurementActionType::none
        && ! measurementAnalysisInFlight
        && ! deviceConfigurationLocked);
}


bool MeasurementComponent::hasInlineFeatureEditor() const noexcept
{
    return inlineFeatureHost.active() || (omnidirectionalComponent != nullptr
        && omnidirectionalComponent->isInlineFeatureEditorActive());
}

void MeasurementComponent::handleInlineFeatureStackChanged()
{
    const auto active = hasInlineFeatureEditor();
    const auto closing = inlineLayoutWasActive && ! active;
    if (active != inlineLayoutWasActive)
    {
        ++inlineLayoutRevision;
        if (active)
        {
            inlineOuterViewport = findParentComponentOfClass<juce::Viewport>();
            if (inlineOuterViewport) inlinePreviousViewPosition = inlineOuterViewport->getViewPosition();
        }
        inlineLayoutWasActive = active;
    }
    const auto layoutRevision = inlineLayoutRevision;
    refreshPreferredContentSize();
    resized();
    if (closing && inlineOuterViewport && inlineLayoutRevision == layoutRevision && ! hasInlineFeatureEditor())
    {
        const auto token = layoutRevision;
        const auto viewport = inlineOuterViewport;
        const auto position = inlinePreviousViewPosition;
        // Consume this editor session's saved position exactly once. Ordinary
        // later height notifications must preserve the user's new scroll.
        inlineOuterViewport = nullptr;
        const juce::Component::SafePointer<MeasurementComponent> safe (this);
        juce::MessageManager::callAsync ([safe, viewport, position, token]
        {
            if (safe && viewport && safe->inlineLayoutRevision == token && ! safe->hasInlineFeatureEditor())
                viewport->setViewPosition (position);
        });
    }
}

void MeasurementComponent::captureInlineEditorContext()
{
    ++inlineEditorRevision;
    inlineSourceGeneration = measurementCallbackGeneration;
    inlineSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    inlineSelectedPath = selectedPlotPathId;
}

bool MeasurementComponent::inlineEditorContextIsCurrent() const
{
    return ! (deviceConfigurationLocked || isMeasurementWorkActive()) && ! audioEngine.isMeasurementWorkflowBusy()
        && inlineSourceGeneration == measurementCallbackGeneration
        && inlineSessionGeneration == audioEngine.getMeasurementSessionGeneration()
        && inlineSelectedPath == selectedPlotPathId;
}

void MeasurementComponent::invalidateInlineFeatureEditor()
{
    if (! inlineFeatureHost.active()) return;
    ++inlineEditorRevision;
    inlineFeatureHost.invalidateSoon();
}

void MeasurementComponent::validateInlineFeatureEditor()
{
    if (inlineFeatureHost.active() && ! inlineEditorContextIsCurrent())
        invalidateInlineFeatureEditor();
}

void MeasurementComponent::openChannelLevels()
{
    if (deviceConfigurationLocked || isMeasurementWorkActive() || audioEngine.isMeasurementWorkflowBusy() || inlineFeatureHost.active()) return;
    captureInlineEditorContext();
    inlineFeatureHost.push (std::make_unique<MeasurementChannelLevels> (audioEngine),
                            juce::String::fromUTF8 ("측정 채널 레벨"));
}

void MeasurementComponent::openImpulseWindowSettings()
{
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("측정 중에는 IR 구간을 바꿀 수 없습니다."));
        return;
    }

    if (inlineFeatureHost.active())
    {
        inlineFeatureHost.toFront (false);
        return;
    }

    measurements::MeasurementPath* selectedPath = nullptr;
    for (const auto& candidate : resultSet.pathsInDisplayOrder())
    {
        if (measurements::measurementPathStableId (candidate.key) == selectedPlotPathId)
        {
            selectedPath = resultSet.findPath (candidate.key);
            break;
        }
    }
    if (selectedPath == nullptr && ! resultSet.pathsInDisplayOrder().empty())
        selectedPath = resultSet.findPath (resultSet.pathsInDisplayOrder().front().key);
    if (selectedPath == nullptr)
        return;

    const auto key = selectedPath->key;
    const auto dialogGeneration = measurementCallbackGeneration;
    const auto dialogSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    const auto directPeak = selectedPath->validatedDirectPeakSample;
    const auto irStart = measurements::findRewStyleIrStart (
        selectedPath->impulseSamples, directPeak);
    captureInlineEditorContext();
    const auto editorRevision = inlineEditorRevision;
    auto content = std::make_unique<measurement_ui::ImpulseWindowSettingsComponent> (
        selectedPath->impulseWindow,
        selectedPath->sampleRate,
        (int) selectedPath->impulseSamples.size(),
        irStart.sample,
        directPeak,
        [safeThis = juce::Component::SafePointer<MeasurementComponent> (this),
         key,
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
            if (safeThis->deviceConfigurationLocked
                || safeThis->isMeasurementWorkActive()
                || safeThis->measurementCallbackGeneration != dialogGeneration
                || safeThis->audioEngine.getMeasurementSessionGeneration() != dialogSessionGeneration)
            {
                safeThis->updateStatus (juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 IR 구간을 바꾸지 않았습니다."));
                return;
            }
            if (applyToAll)
            {
                const auto paths = safeThis->resultSet.pathsInDisplayOrder();
                for (const auto& path : paths)
                    if (auto* stored = safeThis->resultSet.findPath (path.key))
                        stored->impulseWindow = settings;
            }
            else if (auto* stored = safeThis->resultSet.findPath (key))
            {
                stored->impulseWindow = settings;
            }
            safeThis->updatePreview();
        });

    content->setSize (650, 380);
    inlineFeatureHost.push (std::move (content), juce::String::fromUTF8 ("IR 구간"));
}

void MeasurementComponent::updateItdGuide (const std::array<std::vector<float>, 4>& previewChannels, PreviewStage stage)
{
    const auto sampleRate = std::isfinite (assembledResult.sampleRate) && assembledResult.sampleRate > 0.0
        ? assembledResult.sampleRate
        : activePreparedSweep.definition.sampleRate;
    BrirItdAnalysisOptions options;
    if (stage == PreviewStage::finalBrir)
    {
        const auto processingOptions = buildProcessingOptions();
        options.expectedDirectPeakSample = processingOptions.preRollSamples;
        options.directPeakSearchRadiusSamples = 256;
    }

    const auto info = analyseBrirItd (previewChannels, sampleRate, options);
    if (! info.valid)
    {
        arrivalPreviewSummary = juce::String::fromUTF8 ("도달 시간 / ITD\n정렬을 확인하려면 좌우를 모두 측정하세요.");
        refreshPreviewInformationText();
        return;
    }

    const auto absDeltaUs = std::abs (info.deltaUs);
    const auto roughDegrees = juce::jlimit (0.0, 15.0, absDeltaUs / 16.0);
    juce::String guide;
    if (info.warning.isNotEmpty())
        guide = info.warning;
    else if (absDeltaUs < 60.0)
        guide = juce::String::fromUTF8 ("시간 정렬이 비슷합니다");
    else
    {
        const auto turnText = info.deltaUs > 0.0 ? juce::String::fromUTF8 ("머리를 오른쪽으로 조금 돌려 보세요") : juce::String::fromUTF8 ("머리를 왼쪽으로 조금 돌려 보세요");
        guide = turnText + juce::String (" (~") + juce::String (roughDegrees, 1) + juce::String::fromUTF8 (" 도, 추정값; 차이가 커지면 반대로 돌리세요)");
    }

    arrivalPreviewSummary = juce::String::fromUTF8 ("도달 시간 / ITD")
                            + juce::String ("\nL ") + juce::String (info.leftItdUs, 1) + " us"
                            + " | R " + juce::String (info.rightItdUs, 1) + " us"
                            + "\nDelta " + juce::String (info.deltaUs, 1) + " us"
                            + " | Cross peak " + juce::String (info.leftCrossPeakRelativeDb, 1)
                            + "/" + juce::String (info.rightCrossPeakRelativeDb, 1) + " dB"
                            + "\n" + guide;
    refreshPreviewInformationText();
}

void MeasurementComponent::updateInputDiagnostics (bool forceDetails)
{
    // UI-only observer: no device queries or wall-clock work enter the callback.
    const auto now = juce::Time::getMillisecondCounterHiRes();
    MeasurementAudioEngine::InputDiagnostics next;
    const auto snapshotRead = audioEngine.getInputDiagnostics (next);
    if (snapshotRead)
    {
        if (! inputDiagnosticsObserved
            || next.lifecycleGeneration != observedInputDiagnostics.lifecycleGeneration
            || next.selectedChannels != observedInputDiagnostics.selectedChannels)
        {
            diagnosticCallbackAdvancedAt = diagnosticMeasurementAdvancedAt = diagnosticPreviewAdvancedAt = 0.0;
            inputDiagnosticsObserved = true;
        }
        else
        {
            if (next.callbackCount != observedInputDiagnostics.callbackCount)
                diagnosticCallbackAdvancedAt = now;
            if (next.measurementBlockCount != observedInputDiagnostics.measurementBlockCount)
                diagnosticMeasurementAdvancedAt = now;
            if (next.previewCount != observedInputDiagnostics.previewCount)
                diagnosticPreviewAdvancedAt = now;
        }
        observedInputDiagnostics = next;
    }
    const auto& d = observedInputDiagnostics;
    const auto fresh = [now] (double advancedAt) { return advancedAt > 0.0 && now - advancedAt < 1000.0; };
    diagnosticRawFresh = inputDiagnosticsObserved && d.deviceRunning && fresh (diagnosticCallbackAdvancedAt);
    const auto visibleInputs = isOmnidirectionalMode() && omnidirectionalComponent != nullptr
        ? std::array<int, 2> { omnidirectionalComponent->getSelectedDiagnosticInputChannel(), -1 }
        : selectedBinauralInputChannels();
    diagnosticPreviewFresh = diagnosticRawFresh && fresh (diagnosticPreviewAdvancedAt)
        && d.available[0] && (isOmnidirectionalMode() || d.available[1])
        && visibleInputs == d.selectedChannels;
    const auto measurementFresh = diagnosticRawFresh && fresh (diagnosticMeasurementAdvancedAt);
    // Device queries and report formatting are explicitly requested support work.
    // Timer ticks only maintain cheap freshness counters used by active meters.
    if (! forceDetails)
        return;

    auto& manager = audioEngine.getDeviceManager();
    const auto setup = manager.getAudioDeviceSetup();
    auto* device = manager.getCurrentAudioDevice();
    const auto activeInputs = audioEngine.measurementInputMask();
    const auto channelList = [] (const juce::BigInteger& mask)
    {
        juce::StringArray channels;
        for (auto channel = mask.findNextSetBit (0); channel >= 0; channel = mask.findNextSetBit (channel + 1))
            channels.add (juce::String (channel + 1));
        return channels.isEmpty() ? juce::String ("none") : channels.joinIntoString (", ");
    };
    const auto level = [] (float linear)
    {
        return linear > 0.0f ? juce::String (20.0f * std::log10 (linear), 1) + " dBFS"
                             : juce::String (juce::String::fromUTF8 ("-inf dBFS (디지털 무음)"));
    };
    auto inputError = measurementInputSelector != nullptr ? measurementInputSelector->getLastInputError() : juce::String();
    const auto requiredChannels = isOmnidirectionalMode() ? 1 : 2;
    const auto uiInputs = isOmnidirectionalMode() && omnidirectionalComponent != nullptr
        ? std::array<int, 2> { omnidirectionalComponent->getSelectedDiagnosticInputChannel(), -1 }
        : selectedBinauralInputChannels();
    auto selectionMismatch = false;
    for (int i = 0; i < requiredChannels; ++i)
        selectionMismatch = selectionMismatch || uiInputs[(size_t) i] != d.selectedChannels[(size_t) i]
            || uiInputs[(size_t) i] < 0 || ! activeInputs[uiInputs[(size_t) i]];
    bool selectedAvailable = true, silent = true, nonFinite = false;
    for (int i = 0; i < requiredChannels; ++i)
    {
        selectedAvailable = selectedAvailable && d.selectedChannels[(size_t) i] >= 0 && d.available[(size_t) i];
        silent = silent && d.peakAbs[(size_t) i] == 0.0f;
        nonFinite = nonFinite || d.nonFiniteSamples[(size_t) i] > 0;
    }
    juce::String state, advice;
    if (inputError.isNotEmpty())
    {
        state = juce::String::fromUTF8 ("입력 설정 실패. 이전 장치로 복원됐을 수 있습니다");
        advice = juce::String::fromUTF8 ("위에서 마이크를 다시 선택하고 아래 연결 오류를 확인하세요.");
    }
    else if (device == nullptr || activeInputs.isZero())
    {
        state = juce::String::fromUTF8 ("활성 마이크 입력 없음");
        advice = juce::String::fromUTF8 ("마이크 장치를 선택하고 물리 입력 채널을 켜세요.");
    }
    else if (! diagnosticRawFresh)
    {
        state = d.callbackCount == 0 ? juce::String::fromUTF8 ("오디오 콜백이 감지되지 않음") : juce::String::fromUTF8 ("최신 입력 없음 / 다음 오디오 콜백 대기 중");
        advice = juce::String::fromUTF8 ("장치를 다시 선택하고 레벨 확인을 다시 시도하세요. 계속되면 진단을 복사하세요.");
    }
    else if (selectionMismatch)
    {
        state = juce::String::fromUTF8 ("선택한 마이크와 실제 입력이 다름");
        advice = juce::String::fromUTF8 ("물리 채널을 다시 선택하고 레벨 확인을 다시 시도하세요. 계속되면 진단을 복사하세요.");
        diagnosticPreviewFresh = false;
    }
    else if (! selectedAvailable)
    {
        state = juce::String::fromUTF8 ("선택한 마이크 채널이 오디오 입력에 없음");
        advice = juce::String::fromUTF8 ("활성 물리 마이크 채널을 선택한 뒤 레벨 확인을 다시 시도하세요.");
    }
    else if (nonFinite)
    {
        state = juce::String::fromUTF8 ("입력에 유효하지 않은 샘플이 있음");
        advice = juce::String::fromUTF8 ("마이크 소스/드라이버를 확인하고 진단을 복사하세요.");
    }
    else if (! measurementFresh)
    {
        state = juce::String::fromUTF8 ("장치 입력은 있지만 측정 처리가 진행되지 않음");
        advice = juce::String::fromUTF8 ("진단을 복사하고 측정을 중지한 뒤 레벨 확인을 다시 시도하세요.");
    }
    else if (! diagnosticPreviewFresh)
    {
        state = juce::String::fromUTF8 ("측정 입력은 있지만 미터 표시가 갱신되지 않음");
        advice = juce::String::fromUTF8 ("진단을 복사하고 레벨 확인을 다시 시도하세요.");
    }
    else if (silent)
    {
        state = juce::String::fromUTF8 ("입력은 수신되지만 디지털 무음임");
        advice = juce::String::fromUTF8 ("소스 연결/음소거와 선택한 물리 채널을 확인하세요. 마이크에 말하거나 가볍게 두드려 보세요.");
    }
    else
    {
        state = juce::String::fromUTF8 ("마이크 입력 수신 중");
        advice = juce::String::fromUTF8 ("마이크에 말하거나 가볍게 두드려 아래 원본 레벨을 확인하세요. 스윕 분석은 별도 확인입니다.");
    }
    const auto analysisFailure = isOmnidirectionalMode() && omnidirectionalComponent != nullptr
        ? omnidirectionalComponent->getInputDiagnosticAnalysisFailure() : lastInputAnalysisFailure;
    juce::String text;
    text << "SPARC DSP bug report diagnostics\nCaptured: " << juce::Time::getCurrentTime().toISO8601 (true)
         << "\nEXE: " << juce::File::getSpecialLocation (juce::File::currentExecutableFile).getFullPathName()
         << "\nUI build: " << __DATE__ << " " << __TIME__;
    if (auto* application = juce::JUCEApplicationBase::getInstance())
        text << "\nVersion: " << application->getApplicationVersion();
    text << "\nOS: " << juce::SystemStats::getOperatingSystemName()
         << "\nLogical CPUs: " << juce::SystemStats::getNumCpus()
         << "\nMode: " << (processorIntegrated ? "integrated" : "standalone --capture")
         << " / " << (isOmnidirectionalMode() ? "omnidirectional" : "binaural")
         << "\nState: " << state << "\nNext: " << advice
         << "\nDriver: " << manager.getCurrentAudioDeviceType()
         << "\nActual open device: " << (device != nullptr ? device->getName() : "none")
         << "\nManager input: " << setup.inputDeviceName << "\nManager output: " << setup.outputDeviceName
         << "\nActive physical inputs (1-based): " << channelList (activeInputs)
         << "\nActive physical outputs (1-based): " << channelList (device != nullptr ? device->getActiveOutputChannels() : juce::BigInteger())
         << "\nUI selected physical inputs: " << uiInputs[0] + 1 << ", " << uiInputs[1] + 1 << " (0 = none)"
         << "\nUI / observed selection mismatch: " << (selectionMismatch ? "yes" : "no")
         << "\nConfigured input mask: " << channelList (setup.inputChannels)
         << "\nDefault input channels: " << (setup.useDefaultInputChannels ? "yes" : "no")
         << "\nRate / buffer: " << (device != nullptr ? device->getCurrentSampleRate() : 0.0)
         << " Hz / " << (device != nullptr ? device->getCurrentBufferSizeSamples() : 0)
         << "\nDevice running: " << (d.deviceRunning ? "yes" : "no")
         << "\nLifecycle generation: " << juce::String ((juce::int64) d.lifecycleGeneration)
         << "\nCallbacks / measurement blocks / previews: " << juce::String ((juce::int64) d.callbackCount)
         << " / " << juce::String ((juce::int64) d.measurementBlockCount) << " / " << juce::String ((juce::int64) d.previewCount)
         << "\nCallback channels / samples: " << d.callbackChannels << " / " << d.callbackSamples
         << "\nFresh raw / processing / preview: " << (diagnosticRawFresh ? "yes" : "no")
         << " / " << (measurementFresh ? "yes" : "no") << " / " << (diagnosticPreviewFresh ? "yes" : "no")
         << "\nUI timer running / ticks / last tick age ms: " << (isTimerRunning() ? "yes" : "no")
         << " / " << juce::String ((juce::int64) diagnosticUiTickCount) << " / "
         << (diagnosticUiLastTickMs > 0.0 ? juce::String (now - diagnosticUiLastTickMs, 1) : "never")
         << "\nLatest snapshot read: " << (snapshotRead ? "yes" : "busy; retained prior observation")
         << "\nAction: " << (d.action == MeasurementActionType::capture ? "capture" : d.action == MeasurementActionType::levelCheck ? "Check Levels" : "idle")
         << "\nLive input monitor: " << (audioEngine.getMeasurementActionType() == MeasurementActionType::none
             ? "paused while idle" : "active for Check Levels / capture")
         << "\nCapture / total / playback samples: " << d.captureSamples << " / " << d.captureTotalSamples << " / " << d.playbackSamples
         << "\nMeasurement route: " << (audioEngine.getMeasurementSignalRoute() == MeasurementSignalRoute::processorOutput
             ? "processor final output" : audioEngine.getMeasurementSignalRoute() == MeasurementSignalRoute::processorInput
             ? "processor input" : "device output")
         << "\nProgram source: " << (processorIntegrated && d.callbackCount > 0
             ? (d.programLoopback ? "WASAPI system loopback" : "physical input") : "not observed / standalone")
         << "\nCapture completion: " << audioEngine.getInputDiagnosticCompletionText()
         << "\nLast structured analysis outcome: " << (analysisFailure.isEmpty() ? "no retained analysis failure" : analysisFailure);
    for (int i = 0; i < requiredChannels; ++i)
    {
        const auto index = (size_t) i;
        text << "\nRaw physical input " << (d.selectedChannels[index] >= 0 ? juce::String (d.selectedChannels[index] + 1) : "none") << ": ";
        if (! diagnosticRawFresh || ! d.available[index])
            text << "unavailable / stale (not a silence reading)";
        else
            text << "RMS " << level (d.rmsLinear[index]) << "; peak " << level (d.peakAbs[index])
                 << "; invalid samples " << d.nonFiniteSamples[index];
    }
    if (measurementInputSelector != nullptr)
        text << "\nLast selector request: " << measurementInputSelector->getLastInputRequest()
             << "\nLast selector error: " << inputError;
    text << "\nInitial audio setup error: " << audioInitialisationDiagnosticError;
    text << "\nDevice recovery: " << audioEngine.getDeviceRecoveryStatus();
    if (isOmnidirectionalMode() && omnidirectionalComponent != nullptr)
        text << "\nUI selected physical input: " << omnidirectionalComponent->getSelectedDiagnosticInputChannel() + 1
             << "\nMeasurement / analysis status: " << omnidirectionalComponent->getInputDiagnosticStatus();
    else
        text << "\nMeasurement / analysis status: " << statusLabel.getText();
    if (measurementDevicePanel != nullptr)
        text << "\n\nProcessor audio state:\n" << measurementDevicePanel->getDebugReport();
    const auto recentLog = terminalLines.joinIntoString ("\n");
    text << "\nRecent page log:\n" << recentLog.substring (juce::jmax (0, recentLog.length() - 4000))
         << "\nWindows microphone permission and exclusive-device ownership are unverified possibilities, not confirmed causes."
         << "\nThese raw levels precede program/loopback replacement. Audible sweep playback alone does not verify microphone capture.";
    // Preserve selection/scroll while the user inspects details; explicit Copy refreshes.
    if (forceDetails || ! inputDiagnosticDetails.hasKeyboardFocus (true))
        inputDiagnosticDetails.setText (text, false);
}

void MeasurementComponent::updateLiveMonitor()
{
    if (audioEngine.getMeasurementActionType() == MeasurementActionType::none)
    {
        if (liveIndicatorsDirty)
            resetLiveIndicators();
        return;
    }
    std::array<float, 2> peakAbs {};
    std::array<bool, 2> clip {};
    double sampleRate = 0.0;
    MeasurementActionType action = MeasurementActionType::none;

    if (! diagnosticRawFresh || ! diagnosticPreviewFresh
        || ! audioEngine.getLatestMeasurementInputBlocks (liveMonitorBlocks, sampleRate, action, peakAbs, clip))
    {
        if (liveIndicatorsDirty)
            resetLiveIndicators();
        return;
    }

    if (action == MeasurementActionType::none)
    {
        if (liveIndicatorsDirty)
            resetLiveIndicators();
        return;
    }
    liveIndicatorsDirty = true;
    juce::ignoreUnused (sampleRate);
    for (int channel = 0; channel < 2; ++channel)
    {
        const auto currentDb = toDbFs (peakAbsOf (liveMonitorBlocks[(size_t) channel]));
        const auto currentRmsDb = toDbFs ((float) rmsOf (liveMonitorBlocks[(size_t) channel]));
        const auto holdDb = toDbFs (peakAbs[(size_t) channel]);
        livePeakDbfs[(size_t) channel] = holdDb;
        liveRmsDbfs[(size_t) channel] = currentRmsDb;
        clipLatched[(size_t) channel] = clip[(size_t) channel];

        juce::ignoreUnused (currentDb);
    }

    if (isOmnidirectionalMode() && omnidirectionalComponent != nullptr)
        omnidirectionalComponent->updateLiveLevel (liveRmsDbfs[0], livePeakDbfs[0], clipLatched[0]);
    else
        liveMonitor->updateLevels ({ { liveRmsDbfs[0], livePeakDbfs[0], clipLatched[0] },
                                     { liveRmsDbfs[1], livePeakDbfs[1], clipLatched[1] } });
}

void MeasurementComponent::resetLiveIndicators()
{
    liveIndicatorsDirty = false;
    livePeakDbfs = { meterMinimumDb, meterMinimumDb };
    liveRmsDbfs = { meterMinimumDb, meterMinimumDb };
    clipLatched = { false, false };
    liveMonitor->clear();
    if (omnidirectionalComponent != nullptr)
        omnidirectionalComponent->resetLiveLevel();
}

bool MeasurementComponent::handleShortcutKeyPress (const juce::KeyPress& key)
{
    if (!isShowing()) return false;
    if (isOmnidirectionalMode() && omnidirectionalComponent != nullptr)
        return omnidirectionalComponent->handleShortcutKeyPress (key);

    if (key == juce::KeyPress::escapeKey)
    {
        if (runningAction != MeasurementActionType::none)
        {
            stopActiveAction();
            return true;
        }

        return false;
    }

    const auto textCharacter = key.getTextCharacter();
    const auto shouldTriggerMeasure = key == juce::KeyPress::returnKey
                                   || key == juce::KeyPress::spaceKey
                                   || textCharacter == 'm'
                                   || textCharacter == 'M';

    if (! shouldTriggerMeasure)
        return false;

    if (headTrackedBundleExportInFlight)
    {
        updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 번들 내보내기가 끝난 뒤 다시 측정하세요."));
        return true;
    }

    if (runningAction == MeasurementActionType::none)
        beginMeasureSequence();
    else
        stopActiveAction();

    return true;
}

void MeasurementComponent::exportMeasurement()
{
    if (microphoneCorrectionNeedsReload)
    {
        updateStatus (juce::String::fromUTF8 ("마이크 역할 변경으로 전체 BRIR 내보내기를 보류했습니다. L/R 보정을 다시 불러오거나 측정하거나 명시적으로 지운 뒤 내보내세요. 기존 응답은 유지됩니다."));
        return;
    }
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("측정 중에는 BRIR을 내보낼 수 없습니다."));
        return;
    }

    if (! leftPass.available || ! rightPass.available)
    {
        updateStatus (juce::String::fromUTF8 ("아직 내보낼 BRIR이 없습니다."));
        appendLog ("Export skipped: there is no BRIR to export.");
        return;
    }

    auto rawOptions = buildProcessingOptions();
    rawOptions.fdwEnabled = false;

    auto exportLeftPass = BrirMeasurementProcessor::rebuildPassFinalStage (leftPass, rawOptions);
    auto exportRightPass = BrirMeasurementProcessor::rebuildPassFinalStage (rightPass, rawOptions);
    applyLoadedMicCalibrationToPass (exportLeftPass);
    applyLoadedMicCalibrationToPass (exportRightPass);
    const auto exportResult = BrirMeasurementProcessor::assembleMeasurement (&exportLeftPass, &exportRightPass);

    if (! exportResult.ready)
    {
        updateStatus (juce::String::fromUTF8 ("내보낼 원본 BRIR을 구성하지 못했습니다."));
        appendLog ("Export skipped: raw cropped BRIR assembly failed.");
        return;
    }

    BrirSanityOptions sanityOptions;
    sanityOptions.expectedSamples = rawOptions.outputLength;
    sanityOptions.expectedSampleRate = exportResult.sampleRate;
    sanityOptions.expectedDirectPeakSample = rawOptions.preRollSamples;
    const auto exportSanity = analyseBrirSanity (exportResult.finalChannels, exportResult.sampleRate, sanityOptions);
    appendLog ("Export preflight " + exportSanity.toLogString());
    if (exportSanity.severity == BrirSanitySeverity::failure)
        updateStatus (juce::String::fromUTF8 ("사전 검사에서 BRIR 신뢰도 문제가 발견됐습니다. 검토용 내보내기는 가능합니다."));
    else if (exportSanity.severity == BrirSanitySeverity::warning)
        updateStatus (juce::String::fromUTF8 ("사전 검사 경고가 있습니다. 내보낼 수 있지만 프로세서 캐시로 전달하지 않습니다."));
    const auto passWarningsClean = exportLeftPass.warnings.isEmpty() && exportRightPass.warnings.isEmpty();
    if (! passWarningsClean)
        appendLog ("Shared BRIR cache handoff will be skipped because one or more capture passes reported direct-peak warnings.");
    const auto mirrorToProcessorCache = shouldMirrorMeasurementToProcessorCache (exportSanity) && passWarningsClean;

    auto exportMeasurementData = BrirData::createFromChannels ("Recorded BRIR",
                                                                      exportResult.sampleRate,
                                                                      exportResult.finalChannels);

    const auto initialFile = buildTimestampedBrirFile (appStateStore.getSharedBrirDirectory());
    const auto exportGeneration = measurementCallbackGeneration;
    const auto exportSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    fileChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8 ("4채널 BRIR 내보내기"), initialFile, "*.wav");
    fileChooser->launchAsync (juce::FileBrowserComponent::saveMode
                              | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
                              [safeThis = juce::Component::SafePointer<MeasurementComponent> (this),
                               exportMeasurementData,
                               mirrorToProcessorCache,
                               exportGeneration,
                               exportSessionGeneration] (const juce::FileChooser& chooser)
                              {
                                  if (safeThis == nullptr)
                                      return;
                                  auto file = normaliseWavExportTarget (chooser.getResult());
                                  if (file == juce::File())
                                      return;
                                  if (safeThis->deviceConfigurationLocked
                                      || safeThis->isMeasurementWorkActive()
                                      || safeThis->measurementCallbackGeneration != exportGeneration
                                      || safeThis->audioEngine.getMeasurementSessionGeneration() != exportSessionGeneration)
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 BRIR을 내보내지 않았습니다."));
                                      safeThis->appendLog ("BRIR export selection ignored after measurement state changed.");
                                      return;
                                  }

                                  juce::String error;
                                  const auto cacheFile = safeThis->appStateStore.getBrirCacheFile();
                                  const auto selectedProcessorCacheFile = isSameFilePath (cacheFile, file);
                                  if (! mirrorToProcessorCache && selectedProcessorCacheFile)
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("내보내기 차단: 신뢰도 문제가 있는 BRIR은 프로세서 캐시를 덮어쓸 수 없습니다."));
                                      safeThis->appendLog ("Export blocked because the selected file is the SPARC DSP processor BRIR cache and preflight did not return a clean sanity result. Choose a normal BRIR file path to save it for inspection.");
                                      return;
                                  }

                                  safeThis->appendLog ("Export started: " + file.getFullPathName());
                                  if (exportMeasurementData->saveToWavFile (file, safeThis->audioEngine.getFormatManager(), error))
                                  {
                                      auto cacheMirrored = selectedProcessorCacheFile || ! mirrorToProcessorCache;
                                      juce::String cacheError;
                                      if (mirrorToProcessorCache && ! selectedProcessorCacheFile)
                                          cacheMirrored = exportMeasurementData->saveToWavFile (cacheFile, safeThis->audioEngine.getFormatManager(), cacheError);

                                      safeThis->writeProcessorRuntimeSnapshotSidecar (file);
                                      if (mirrorToProcessorCache && cacheMirrored && ! selectedProcessorCacheFile)
                                          safeThis->writeProcessorRuntimeSnapshotSidecar (cacheFile);

                                      if (mirrorToProcessorCache && cacheMirrored)
                                          safeThis->updateStatus (juce::String::fromUTF8 ("BRIR을 저장했습니다. XTC에서 불러올 수 있습니다.\n") +
                                                                  juce::String::fromUTF8 ("공간 처리에서 소스, 설계, 설치 상태를 확인하세요."));
                                      else if (mirrorToProcessorCache)
                                      {
                                          safeThis->updateStatus (
                                              juce::String::fromUTF8 ("BRIR을 저장했지만 XTC 캐시 갱신에 실패했습니다.\n") +
                                              juce::String::fromUTF8 ("공간 처리에서 저장한 WAV를 불러와 품질을 확인하세요."));
                                          safeThis->statusLabel.setTooltip (safeThis->statusLabel.getText() + "\n" + cacheError);
                                      }
                                      else
                                          safeThis->updateStatus (juce::String::fromUTF8 ("검토용 BRIR을 저장했습니다. 사전 검사 경고로 XTC 캐시 전달을 건너뛰었습니다.\n") +
                                                                  juce::String::fromUTF8 ("설계 소스로 사용하기 전에 측정 품질을 확인하세요."));
                                      safeThis->appendLog ("Export completed. Wrote raw cropped BRIR without capture-side FDW"
                                                 + juce::String (safeThis->loadedMicCalibration != nullptr && safeThis->applyMicCalibrationToggle.getToggleState()
                                                                     ? ", with loaded binaural L/R correction applied."
                                                                     : "."));
                                      if (! mirrorToProcessorCache)
                                          safeThis->appendLog ("Shared BRIR cache handoff skipped because export preflight did not return a clean sanity result.");
                                      else if (cacheMirrored)
                                          safeThis->appendLog ("Shared BRIR cache updated for SPARC DSP handoff.");
                                      else
                                          safeThis->appendLog ("Shared BRIR cache update failed: " + cacheError);
                                  }
                                  else
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("내보내기 실패: ") + error);
                                      safeThis->appendLog ("Export failed: " + error);
                                  }
                              });
}

void MeasurementComponent::exportHeadTrackedBrirBundle()
{
    if (completedHeadTrackedBundle == nullptr || deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 번들을 내보내기 전에 안내에 따라 9개 위치를 모두 측정하세요."));
        return;
    }

    const auto bundleToExport = completedHeadTrackedBundle;
    auto handoffAllowed = true;
    for (const auto& anchor : bundleToExport->anchors)
    {
        if (anchor.brir == nullptr)
        {
            handoffAllowed = false;
            appendLog ("Head Tracking BRIR Bundle export preflight " + anchor.id + ": missing BRIR asset.");
            continue;
        }

        BrirSanityOptions sanityOptions;
        sanityOptions.expectedSamples = bundleToExport->numSamples;
        sanityOptions.expectedSampleRate = bundleToExport->sampleRate;
        sanityOptions.expectedDirectPeakSample = buildProcessingOptions().preRollSamples;
        const auto report = analyseBrirSanity (*anchor.brir, sanityOptions);
        appendLog ("Head Tracking BRIR Bundle export preflight " + anchor.id + " " + report.toLogString());
        handoffAllowed = handoffAllowed && shouldMirrorMeasurementToProcessorCache (report);
    }
    if (! handoffAllowed)
    {
        updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 번들의 위치 검사 경고가 있습니다. 검토용으로 내보낼 수 있지만 공간 처리로 자동 전달하지 않습니다."));
        appendLog ("Head Tracking BRIR Bundle automatic handoff disabled: all nine BRIR assets must have a clean sanity result.");
    }

    const auto initialFile = buildTimestampedHeadTrackedBrirFile (appStateStore.getSharedBrirDirectory());
    const auto exportGeneration = measurementCallbackGeneration;
    const auto exportSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    fileChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8("머리 추적 BRIR 묶음 내보내기"), initialFile, "*.sparcbrir");
    fileChooser->launchAsync (juce::FileBrowserComponent::saveMode
                              | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
                              [safeThis = juce::Component::SafePointer<MeasurementComponent> (this),
                               bundleToExport,
                               handoffAllowed,
                               exportGeneration,
                               exportSessionGeneration]
                              (const juce::FileChooser& chooser)
                              {
                                  if (safeThis == nullptr)
                                      return;
                                  const auto target = normaliseHeadTrackedBrirExportTarget (chooser.getResult());
                                  if (target == juce::File())
                                      return;
                                  if (safeThis->deviceConfigurationLocked
                                      || safeThis->isMeasurementWorkActive()
                                      || safeThis->measurementCallbackGeneration != exportGeneration
                                      || safeThis->audioEngine.getMeasurementSessionGeneration() != exportSessionGeneration)
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 머리 추적 BRIR 번들을 내보내지 않았습니다."));
                                      safeThis->appendLog ("Head Tracking BRIR Bundle export selection ignored after measurement state changed.");
                                      return;
                                  }

                                  const auto cacheFile = safeThis->appStateStore.getHeadTrackedBrirCacheFile();
                                  if (! handoffAllowed && isSameFilePath (target, cacheFile))
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("내보내기 차단: 경고가 있는 머리 추적 BRIR 번들은 공간 처리 자동 캐시를 덮어쓸 수 없습니다."));
                                      safeThis->appendLog ("Head Tracking BRIR Bundle export blocked because the selected file is the automatic cache and nine-position preflight was not clean.");
                                      return;
                                  }
                                  juce::String workflowError;
                                  if (! safeThis->acquireMeasurementWorkflow (workflowError))
                                  {
                                      safeThis->updateStatus (
                                          juce::String::fromUTF8 ("머리 추적 BRIR 번들 내보내기를 시작하지 못했습니다: ")
                                          + workflowError);
                                      safeThis->appendLog (
                                          "Head Tracking BRIR Bundle export blocked: "
                                          + workflowError);
                                      return;
                                  }
                                  safeThis->headTrackedBundleExportInFlight = true;
                                  safeThis->setDeviceConfigurationLocked (true);
                                  safeThis->updateStatus (juce::String::fromUTF8 ("머리 추적 BRIR 번들을 내보내는 중..."));
                                  safeThis->updateResultSelectionControls();
                                  safeThis->headTrackedBundleExportPool.addJob (
                                      new HeadTrackedBundleExportJob (
                                          safeThis,
                                          bundleToExport,
                                          target,
                                          cacheFile,
                                          handoffAllowed,
                                          exportGeneration), true);
                              });
}

juce::var MeasurementComponent::captureProcessorRuntimeSnapshotSidecarEntry (const juce::String& eventName,
                                                                            int outputChannel) const
{
    auto entry = std::make_unique<juce::DynamicObject>();
    entry->setProperty ("event", eventName);
    entry->setProperty ("timestampLocal", juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H:%M:%S"));
    entry->setProperty ("outputChannel", outputChannel);
    entry->setProperty ("speaker", eventSpeakerLabel (outputChannel));

    const auto snapshotFile = appStateStore.getSharedDiagnosticsDirectory().getChildFile ("active-xtc-runtime.json");
    entry->setProperty ("snapshotSource", snapshotFile.getFullPathName());
    if (! snapshotFile.existsAsFile())
    {
        entry->setProperty ("snapshotAvailable", false);
        entry->setProperty ("error", "Processor XTC runtime snapshot is not available.");
        return juce::var (entry.release());
    }

    const auto snapshotText = snapshotFile.loadFileAsString().trim();
    if (snapshotText.isEmpty())
    {
        entry->setProperty ("snapshotAvailable", false);
        entry->setProperty ("error", "Processor XTC runtime snapshot is empty.");
        return juce::var (entry.release());
    }

    const auto snapshotAgeSeconds = (double) (juce::Time::getCurrentTime().toMilliseconds()
                                              - snapshotFile.getLastModificationTime().toMilliseconds()) / 1000.0;
    entry->setProperty ("snapshotAgeSeconds", snapshotAgeSeconds);

    const auto parsedSnapshot = juce::JSON::parse (snapshotText);
    if (parsedSnapshot.isVoid())
    {
        entry->setProperty ("snapshotAvailable", false);
        entry->setProperty ("processorRuntimeSnapshotRaw", snapshotText);
        entry->setProperty ("error", "Processor XTC runtime snapshot could not be parsed.");
    }
    else
    {
        entry->setProperty ("processorRuntimeSnapshot", parsedSnapshot);
        entry->setProperty ("snapshotAvailable", parsedSnapshot.getDynamicObject() != nullptr);
        if (parsedSnapshot.getDynamicObject() == nullptr)
        {
            entry->setProperty ("error", "Processor XTC runtime snapshot JSON is not an object.");
            entry->setProperty ("processorRuntimeSnapshotRaw", snapshotText);
        }
    }

    return juce::var (entry.release());
}

void MeasurementComponent::commitStagedMeasurementRuntimeSnapshots (bool replaceLeft,
                                                                     bool replaceRight)
{
    juce::Array<juce::var> nextSnapshots;
    if (! replaceLeft || ! replaceRight)
    {
        for (const auto& entry : measurementPassRuntimeSnapshots)
        {
            const auto* object = entry.getDynamicObject();
            const auto outputChannel = object != nullptr && object->hasProperty ("outputChannel")
                ? (int) object->getProperty ("outputChannel") : -1;
            if ((outputChannel == 0 && replaceLeft)
                || (outputChannel == 1 && replaceRight))
                continue;
            nextSnapshots.add (entry);
        }
    }

    nextSnapshots.addArray (stagedMeasurementPassRuntimeSnapshots);
    measurementPassRuntimeSnapshots = std::move (nextSnapshots);
    stagedMeasurementPassRuntimeSnapshots.clear();
}

void MeasurementComponent::appendProcessorRuntimeSnapshotLog (const juce::var& entry, const juce::String& context)
{
    const auto* entryObject = entry.getDynamicObject();
    if (entryObject == nullptr)
    {
        appendLog (context + " processor snapshot unavailable: invalid sidecar entry.");
        return;
    }

    const auto error = objectString (entryObject, "error");
    if (error.isNotEmpty())
    {
        appendLog (context + " processor snapshot unavailable: " + error);
        return;
    }

    const auto snapshotAgeSeconds = objectDouble (entryObject, "snapshotAgeSeconds", -1.0);
    if (snapshotAgeSeconds > 5.0)
        appendLog (context + " processor snapshot is stale by "
                   + juce::String (snapshotAgeSeconds, 1)
                   + " s; sidecar is still written for traceability.");

    const auto* snapshot = entryObject->getProperty ("processorRuntimeSnapshot").getDynamicObject();
    if (snapshot == nullptr)
    {
        appendLog (context + " processor snapshot JSON is not an object; sidecar is still written.");
        return;
    }

    const auto fingerprint = objectString (snapshot, "staticFilterFingerprint");
    const auto generation = objectString (snapshot, "staticFilterGeneration");
    const auto callbacks = objectString (snapshot, "staticFilterCallbacksSinceInstall");
    const auto staticFilterLoaded = objectBool (snapshot, "staticFilterLoaded", false);
    const auto xtcBypassed = objectBool (snapshot, "xtcBypassed", true);

    appendLog (context + " processor XTC runtime | fp "
               + (fingerprint.isNotEmpty() ? fingerprint : juce::String ("unknown"))
               + " | gen " + (generation.isNotEmpty() ? generation : juce::String ("?"))
               + " | callbacks " + (callbacks.isNotEmpty() ? callbacks : juce::String ("?"))
               + " | age " + juce::String (snapshotAgeSeconds, 1) + " s"
               + " | XTC " + juce::String (xtcBypassed ? "bypassed" : "active"));

    if (! staticFilterLoaded)
        appendLog ("Warning: processor reported no loaded static XTC filter at " + context + ".");
    if (xtcBypassed)
        appendLog ("Warning: if this was intended as an XTC ON measurement, repeat with XTC bypass disabled.");
}

void MeasurementComponent::writeProcessorRuntimeSnapshotSidecar (const juce::File& exportedWavFile)
{
    if (exportedWavFile == juce::File())
        return;

    auto exportEntry = captureProcessorRuntimeSnapshotSidecarEntry ("export", -1);
    const auto* exportObject = exportEntry.getDynamicObject();

    auto root = std::make_unique<juce::DynamicObject>();
    root->setProperty ("schema", "sparc-dsp-measurement-export-runtime-sidecar-v2");
    root->setProperty ("timestampLocal", juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H:%M:%S"));
    root->setProperty ("exportedWav", exportedWavFile.getFullPathName());
    root->setProperty ("injectionStage", "processorInput");

    juce::Array<juce::var> channelMappings;
    const auto addChannelMapping = [&channelMappings] (int wavChannel,
                                                       const char* label,
                                                       int processorInput,
                                                       int measurementInput)
    {
        auto* mapping = new juce::DynamicObject();
        mapping->setProperty ("wavChannel", wavChannel);
        mapping->setProperty ("label", label);
        mapping->setProperty ("processorInput", processorInput + 1);
        mapping->setProperty ("measurementInput", measurementInput + 1);
        channelMappings.add (juce::var (mapping));
    };
    if (leftPass.available)
    {
        addChannelMapping (1, "Input L-L", 0, leftPass.captureInputChannels[0]);
        addChannelMapping (2, "Input L-R", 0, leftPass.captureInputChannels[1]);
    }
    if (rightPass.available)
    {
        // The legacy-compatible BRIR WAV order remains FLL, FLR, FRL, FRR.
        addChannelMapping (3, "Input R-L", 1, rightPass.captureInputChannels[0]);
        addChannelMapping (4, "Input R-R", 1, rightPass.captureInputChannels[1]);
    }
    root->setProperty ("channels", channelMappings);

    if (exportObject != nullptr)
    {
        root->setProperty ("snapshotSource", objectString (exportObject, "snapshotSource"));
        root->setProperty ("snapshotAgeSeconds", objectDouble (exportObject, "snapshotAgeSeconds", -1.0));
        const auto parsedSnapshot = exportObject->getProperty ("processorRuntimeSnapshot");
        if (! parsedSnapshot.isVoid())
            root->setProperty ("processorRuntimeSnapshot", parsedSnapshot);
        const auto rawSnapshot = exportObject->getProperty ("processorRuntimeSnapshotRaw");
        if (! rawSnapshot.isVoid())
            root->setProperty ("processorRuntimeSnapshotRaw", rawSnapshot);
        root->setProperty ("exportRuntimeSnapshot", exportEntry);
    }

    juce::Array<juce::var> passSnapshots;
    for (const auto& entry : measurementPassRuntimeSnapshots)
        passSnapshots.add (entry);
    root->setProperty ("measurementPassRuntimeSnapshots", juce::var (passSnapshots));

    appendProcessorRuntimeSnapshotLog (exportEntry, juce::String::fromUTF8("내보내기"));

    const auto sidecarFile = exportedWavFile.getSiblingFile (exportedWavFile.getFileNameWithoutExtension() + ".xtc-runtime.json");
    if (sidecarFile.replaceWithText (juce::JSON::toString (juce::var (root.release()), true)))
        appendLog ("Processor XTC runtime sidecar written: " + sidecarFile.getFullPathName());
    else
        appendLog ("Processor XTC runtime sidecar write failed: " + sidecarFile.getFullPathName());
}

void MeasurementComponent::exportMicCalibration()
{
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("측정 중에는 양 귀 마이크 L/R 보정을 내보낼 수 없습니다."));
        return;
    }

    if (loadedMicCalibration == nullptr)
    {
        updateStatus (juce::String::fromUTF8 ("아직 내보낼 양 귀 마이크 L/R 보정이 없습니다."));
        appendLog ("Binaural L/R correction export skipped: there is no loaded or measured calibration.");
        return;
    }

    const auto initialFile = buildTimestampedMicCalibrationFile (appStateStore.getSharedMicCalibrationDirectory());
    const auto exportGeneration = measurementCallbackGeneration;
    const auto exportSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    fileChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8("양 귀 좌·우 차이 보정 내보내기"), initialFile, "*.wav");
    fileChooser->launchAsync (juce::FileBrowserComponent::saveMode
                              | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
                              [safeThis = juce::Component::SafePointer<MeasurementComponent> (this),
                               calibration = loadedMicCalibration,
                               exportGeneration,
                               exportSessionGeneration] (const juce::FileChooser& chooser)
                              {
                                  if (safeThis == nullptr)
                                      return;
                                  auto file = normaliseWavExportTarget (chooser.getResult());
                                  if (file == juce::File())
                                      return;
                                  if (safeThis->deviceConfigurationLocked
                                      || safeThis->isMeasurementWorkActive()
                                      || safeThis->measurementCallbackGeneration != exportGeneration
                                      || safeThis->audioEngine.getMeasurementSessionGeneration() != exportSessionGeneration)
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 양 귀 마이크 L/R 보정을 내보내지 않았습니다."));
                                      return;
                                  }

                                  juce::String error;
                                  safeThis->appendLog ("Binaural L/R correction export started: " + file.getFullPathName());
                                  if (calibration->saveToWavFile (file, safeThis->audioEngine.getFormatManager(), error))
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 내보냈습니다."));
                                      safeThis->appendLog ("Binaural L/R correction export completed.");
                                  }
                                  else
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정 내보내기 실패: ") + error);
                                      safeThis->appendLog ("Binaural L/R correction export failed: " + error);
                                  }
                              });
}

bool MeasurementComponent::canApplyLoadedMicCalibration() const noexcept
{
    return ! deviceConfigurationLocked
        && ! isMeasurementWorkActive()
        && loadedMicCalibration != nullptr
        && loadedMicCalibrationCompensation.valid;
}

void MeasurementComponent::refreshMicCalibrationApplyToggle()
{
    if (loadedMicCalibration == nullptr || ! loadedMicCalibrationCompensation.valid)
        applyMicCalibrationToggle.setToggleState (false, juce::dontSendNotification);

    applyMicCalibrationToggle.setEnabled (canApplyLoadedMicCalibration());
}

void MeasurementComponent::applyMicCalibrationToggleChanged()
{
    if (! canApplyLoadedMicCalibration())
    {
        applyMicCalibrationToggle.setToggleState (false, juce::dontSendNotification);
        refreshMicCalibrationApplyToggle();
        updateStatus (loadedMicCalibration != nullptr && loadedMicCalibrationCompensation.valid
                          ? juce::String::fromUTF8 ("측정 중에는 양 귀 마이크 L/R 보정을 바꿀 수 없습니다.")
                          : juce::String::fromUTF8 ("사용하기 전에 유효한 양 귀 마이크 L/R 보정을 불러오세요."));
        return;
    }

    rebuildProcessedMeasurement();
    updateSummary();
    updatePreview();
    updateStatus (applyMicCalibrationToggle.getToggleState()
                      ? juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 켰습니다.")
                      : juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 껐습니다."));
}

void MeasurementComponent::showMicCalibrationLoadMenu()
{
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("측정 중에는 양 귀 마이크 L/R 보정을 바꿀 수 없습니다."));
        appendLog ("Binaural L/R correction change blocked while measurement work is active.");
        return;
    }

    const auto menuGeneration = measurementCallbackGeneration;
    const auto menuSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    if (loadedMicCalibration == nullptr)
    {
        loadMicCalibration();
        return;
    }

    juce::PopupMenu menu;
    menu.addItem (1, juce::String::fromUTF8("다른 보정 열기..."));
    menu.addSeparator();
    menu.addItem (2, juce::String::fromUTF8("현재 보정 연결 해제"));
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&loadMicCalibrationButton),
                        [safeThis = juce::Component::SafePointer<MeasurementComponent> (this),
                         menuGeneration,
                         menuSessionGeneration] (int result)
                        {
                            if (safeThis == nullptr)
                                return;
                            if (result != 0
                                && (safeThis->deviceConfigurationLocked
                                    || safeThis->isMeasurementWorkActive()
                                    || safeThis->measurementCallbackGeneration != menuGeneration
                                    || safeThis->audioEngine.getMeasurementSessionGeneration() != menuSessionGeneration))
                            {
                                safeThis->updateStatus (juce::String::fromUTF8 ("측정 중에는 양 귀 마이크 L/R 보정을 바꿀 수 없습니다."));
                                safeThis->appendLog ("Binaural L/R correction menu action blocked while measurement work is active.");
                                return;
                            }
                            if (result == 1)
                            {
                                safeThis->loadMicCalibration();
                                return;
                            }
                            if (result == 2)
                                safeThis->clearMicCalibration();
                        });
}
void MeasurementComponent::loadMicCalibration()
{
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("측정 중에는 양 귀 마이크 L/R 보정을 불러올 수 없습니다."));
        appendLog ("Binaural L/R correction load blocked while measurement work is active.");
        return;
    }

    const auto initialDirectory = appStateStore.getSharedMicCalibrationDirectory();
    const auto loadGeneration = measurementCallbackGeneration;
    const auto loadSessionGeneration = audioEngine.getMeasurementSessionGeneration();
    fileChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정 불러오기"), initialDirectory, "*.wav");
    fileChooser->launchAsync (juce::FileBrowserComponent::openMode
                              | juce::FileBrowserComponent::canSelectFiles,
                              [safeThis = juce::Component::SafePointer<MeasurementComponent> (this),
                               loadGeneration,
                               loadSessionGeneration] (const juce::FileChooser& chooser)
                              {
                                  if (safeThis == nullptr)
                                      return;
                                  const auto file = chooser.getResult();
                                  if (file == juce::File())
                                      return;

                                  if (safeThis->deviceConfigurationLocked
                                      || safeThis->isMeasurementWorkActive()
                                      || safeThis->measurementCallbackGeneration != loadGeneration
                                      || safeThis->audioEngine.getMeasurementSessionGeneration() != loadSessionGeneration)
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("측정이 진행 중이거나 결과가 갱신되어 양 귀 마이크 L/R 보정을 불러오지 않았습니다."));
                                      safeThis->appendLog ("Binaural L/R correction file selection ignored after measurement state changed.");
                                      return;
                                  }

                                  auto result = MicCalibrationData::loadFromFile (file, safeThis->audioEngine.getFormatManager());
                                  if (! result)
                                  {
                                      safeThis->updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정 불러오기 실패: ") + result.error);
                                      safeThis->appendLog ("Binaural L/R correction load failed: " + result.error);
                                      return;
                                  }

                                  safeThis->loadedMicCalibration = std::move (result.data);
                                  safeThis->loadedMicCalibrationCompensation = deriveMicCalibrationCompensation (*safeThis->loadedMicCalibration);
                                  safeThis->microphoneCorrectionNeedsReload = false;
                                  const auto correctionUsable = safeThis->loadedMicCalibrationCompensation.valid;
                                  safeThis->applyMicCalibrationToggle.setToggleState (correctionUsable, juce::dontSendNotification);
                                  safeThis->refreshMicCalibrationApplyToggle();
                                  safeThis->appendLog ("Binaural L/R correction loaded: " + file.getFullPathName());
                                  safeThis->appendLog (describeMicCalibrationCompensation (safeThis->loadedMicCalibrationCompensation));
                                  safeThis->rebuildProcessedMeasurement();
                                  safeThis->updateSummary();
                                  safeThis->updatePreview();
                                  safeThis->updateStatus (correctionUsable ? juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 불러오고 켰습니다.")
                                                                           : juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 불러왔지만 사용할 수 없어 켜지 않았습니다."));
                              });
}

void MeasurementComponent::clearMicCalibration()
{
    if (deviceConfigurationLocked || isMeasurementWorkActive())
    {
        updateStatus (juce::String::fromUTF8 ("측정 중에는 양 귀 마이크 L/R 보정을 지울 수 없습니다."));
        appendLog ("Binaural L/R correction clear blocked while measurement work is active.");
        return;
    }

    loadedMicCalibration.reset();
    applyMicCalibrationToggle.setToggleState (false, juce::dontSendNotification);
    loadedMicCalibrationCompensation = {};
    microphoneCorrectionNeedsReload = false;
    refreshMicCalibrationApplyToggle();
    micCalibrationPass = {};
    rebuildProcessedMeasurement();
    updateSummary();
    updatePreview();
    updateStatus (juce::String::fromUTF8 ("양 귀 마이크 L/R 보정을 지웠습니다."));
    appendLog ("Binaural L/R correction cleared.");
}

MeasurementComponent::PreviewStage MeasurementComponent::getSelectedPreviewStage() const noexcept
{
    switch (stageBox.getSelectedId())
    {
        case 1: return PreviewStage::rawRecording;
        case 2: return PreviewStage::deconvolvedIr;
        default: return PreviewStage::finalBrir;
    }
}

bool MeasurementComponent::ensureMeasurementReady (bool requireStereo, bool requireSampleRateMatch, juce::String& error) const
{
    if (audioEngine.isMeasurementWorkflowBusy())
    {
        error = juce::String::fromUTF8 ("다른 측정이나 분석이 진행 중입니다.");
        return false;
    }

    auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice();
    if (device == nullptr)
    {
        error = juce::String::fromUTF8 ("활성 오디오 장치가 없습니다.");
        return false;
    }

    const auto activeInputs = audioEngine.measurementInputMask();
    const auto activeOutputs = device->getActiveOutputChannels();

    if (requireStereo && activeInputs.countNumberOfSetBits() < 2)
    {
        error = juce::String::fromUTF8 ("양 귀 측정용 마이크 채널 2개를 켜세요.");
        return false;
    }

    if (! processorIntegrated && requireStereo && (! activeOutputs[0] || ! activeOutputs[1]))
    {
        error = juce::String::fromUTF8 ("측정하려면 출력 채널 1과 2를 모두 켜야 합니다.");
        return false;
    }

    if (requireSampleRateMatch && (! std::isfinite (device->getCurrentSampleRate()) || device->getCurrentSampleRate() <= 0.0))
    {
        error = juce::String::fromUTF8 ("활성 장치의 샘플레이트가 유효하지 않습니다.");
        return false;
    }

    error.clear();
    return true;
}

BrirMeasurementProcessor::SweepDefinition MeasurementComponent::buildSweepDefinition (double sampleRate) const
{
    return resolveCurrentSweep (sampleRate).definition;
}

measurements::ResolvedMeasurementSweep MeasurementComponent::resolveCurrentSweep (double sampleRate) const
{
    return measurements::resolveMeasurementSweep (
        measurements::MeasurementDomain::binaural,
        { sweepStartSlider.getValue(), sweepEndSlider.getValue() },
        sampleRate,
        sweepDurationSlider.getValue(),
        256,
        (int) std::round (0.35 * sampleRate));
}

std::array<int, 2> MeasurementComponent::selectedBinauralInputChannels() const
{
    if (measurementInputSelector != nullptr)
        return measurementInputSelector->selectedEarInputs();
    std::array<int, 2> result { -1, -1 };
    if (auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice())
    {
        const auto active = measurementInputSelector != nullptr
            ? measurementInputSelector->getSelectedMicrophones() : audioEngine.measurementInputMask();
        auto destination = 0;
        for (auto channel = active.findNextSetBit (0);
             channel >= 0 && destination < 2;
             channel = active.findNextSetBit (channel + 1))
            result[(size_t) destination++] = channel;
    }
    return result;
}

BrirMeasurementProcessor::ProcessingOptions MeasurementComponent::buildProcessingOptions() const
{
    BrirMeasurementProcessor::ProcessingOptions options;
    options.outputLength = 8192;
    options.preRollSamples = 256;
    options.fdwEnabled = false;
    options.fdwCycles = 6.0;
    return options;
}

BrirMeasurementProcessor::PreparedSweep MeasurementComponent::buildPreparedSweep (double sampleRate) const
{
    return BrirMeasurementProcessor::prepareSweep (buildSweepDefinition (sampleRate));
}

void MeasurementComponent::saveMeasurementPreferences() const
{
    auto preferences = appStateStore.loadMeasurementPreferences();
    preferences.binauralSweepStartHz = sweepStartSlider.getValue();
    preferences.binauralSweepEndHz = sweepEndSlider.getValue();
    appStateStore.saveMeasurementPreferences (preferences);
}

std::array<std::vector<float>, 2> MeasurementComponent::buildLevelCheckSignals (double sampleRate) const
{
    const auto band = selectedLevelCheckBand();
    return { BrirMeasurementProcessor::createBandPassedPinkNoise (sampleRate, 1.0, band, 0x51A3),
             BrirMeasurementProcessor::createBandPassedPinkNoise (sampleRate, 1.0, band, 0x9C27) };
}

BrirMeasurementProcessor::LevelCheckBand MeasurementComponent::selectedLevelCheckBand() const noexcept
{
    if (levelBandBox.getSelectedId() == 2)
        return BrirMeasurementProcessor::LevelCheckBand::lowFrequency;
    if (levelBandBox.getSelectedId() == 3)
        return BrirMeasurementProcessor::LevelCheckBand::fullRange;
    return BrirMeasurementProcessor::LevelCheckBand::speaker;
}

juce::String MeasurementComponent::describeActiveDevice() const
{
    const auto& manager = audioEngine.getDeviceManager();
    auto* device = manager.getCurrentAudioDevice();
    if (device == nullptr)
        return juce::String::fromUTF8 ("활성 오디오 장치가 없습니다.");

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    manager.getAudioDeviceSetup (setup);

    return "Active device | type: " + manager.getCurrentAudioDeviceType()
         + " | input: " + audioEngine.measurementMicrophoneName()
         + " | output: " + setup.outputDeviceName
         + " | sample rate " + juce::String (device->getCurrentSampleRate(), 1) + " Hz"
         + " | active inputs " + juce::String (audioEngine.measurementInputMask().countNumberOfSetBits())
         + " | active outputs " + juce::String (device->getActiveOutputChannels().countNumberOfSetBits());
}

double MeasurementComponent::getPlaybackGainLinear() const
{
    return juce::Decibels::decibelsToGain ((float) sweepGainSlider.getValue());
}

double MeasurementComponent::getMicCalibrationPlaybackGainLinear() const
{
    return juce::Decibels::decibelsToGain ((float) (sweepGainSlider.getValue() + micCalibrationExtraPlaybackAttenuationDb));
}

std::array<std::vector<float>, 4> MeasurementComponent::buildPreviewChannels (PreviewStage stage) const
{
    std::array<std::vector<float>, 4> channels;

    if (stage == PreviewStage::rawRecording)
    {
        if (leftPass.available) { channels[0] = leftPass.rawInputs[0]; channels[1] = leftPass.rawInputs[1]; }
        if (rightPass.available) { channels[2] = rightPass.rawInputs[0]; channels[3] = rightPass.rawInputs[1]; }
        if (! leftPass.available && ! rightPass.available && micCalibrationPass.available)
        {
            channels[0] = micCalibrationPass.rawInputs[0];
            channels[1] = micCalibrationPass.rawInputs[1];
        }
    }
    else if (stage == PreviewStage::deconvolvedIr)
    {
        if (leftPass.available) { channels[0] = leftPass.deconvolvedResponses[0]; channels[1] = leftPass.deconvolvedResponses[1]; }
        if (rightPass.available) { channels[2] = rightPass.deconvolvedResponses[0]; channels[3] = rightPass.deconvolvedResponses[1]; }
        if (! leftPass.available && ! rightPass.available && micCalibrationPass.available)
        {
            channels[0] = micCalibrationPass.deconvolvedResponses[0];
            channels[1] = micCalibrationPass.deconvolvedResponses[1];
        }
    }
    else
    {
        if (assembledResult.ready) channels = assembledResult.finalChannels;
        else
        {
            if (leftPass.available) { channels[0] = leftPass.finalResponses[0]; channels[1] = leftPass.finalResponses[1]; }
            if (rightPass.available) { channels[2] = rightPass.finalResponses[0]; channels[3] = rightPass.finalResponses[1]; }
            if (! leftPass.available && ! rightPass.available && micCalibrationPass.available)
            {
                channels[0] = micCalibrationPass.finalResponses[0];
                channels[1] = micCalibrationPass.finalResponses[1];
            }
        }
    }

    return channels;
}

void MeasurementComponent::timerCallback()
{
    validateInlineFeatureEditor();
    ++diagnosticUiTickCount;
    diagnosticUiLastTickMs = juce::Time::getMillisecondCounterHiRes();
    // Do not post JUCE messages from the realtime callback: async message posting
    // may block. The UI timer owns result delivery on the message thread instead.
    audioEngine.dispatchPendingMeasurementCompletion();
    if (omnidirectionalComponent != nullptr)
        omnidirectionalComponent->syncAudioState();
    const auto omnidirectionalActionActive = omnidirectionalComponent != nullptr
        && omnidirectionalComponent->isActionActive();
    const auto workActive = isMeasurementWorkActive() || omnidirectionalActionActive;
    setDeviceConfigurationLocked (workActive);

    if (measurementWorkflowLeaseHeld
        && runningAction != MeasurementActionType::none
        && measurementWorkflowDeviceLifecycleGeneration
            != audioEngine.getAudioDeviceLifecycleGeneration())
    {
        stopActiveAction();
        updateStatus (juce::String::fromUTF8 ("측정 사이에 오디오 장치가 연결 해제되거나 다시 시작되어 중지했습니다."));
        appendLog ("Measurement workflow invalidated by an audio-device lifecycle change.");
        return;
    }

    const auto awaitingGuidedPose =
        headTrackedCaptureStage == HeadTrackedCaptureStage::awaitingAnchor;
    if (runningAction == MeasurementActionType::capture
        && ! measurementAnalysisInFlight
        && ! awaitingGuidedPose
        && ! audioEngine.isMeasurementSessionBusy())
    {
        stopActiveAction();
        updateStatus (juce::String::fromUTF8 ("오디오 장치가 연결 해제되거나 다시 시작되거나 녹음을 취소하여 측정을 중지했습니다."));
        appendLog ("Measurement capture stopped outside the active page workflow.");
    }

    const auto capturingAnchorIndex =
        headTrackedCaptureStage == HeadTrackedCaptureStage::capturingAnchor
        && headTrackedCapturingAnchorIndex < headTrackedAnchors.size()
            ? (int) headTrackedCapturingAnchorIndex : -1;
    if (capturingAnchorIndex >= 0
        && activeWorkflow == CaptureWorkflow::brirMeasurement)
    {
        juce::String poseError;
        if (! validateHeadTrackedAnchorPose (
                capturingAnchorIndex, "during anchor capture", poseError))
        {
            abortHeadTrackedCaptureForPoseGuard (poseError);
            return;
        }
    }

    updateHeadTrackedCapture();

    if (runningAction == MeasurementActionType::levelCheck
        && audioEngine.getMeasurementActionType() == MeasurementActionType::none)
    {
        runningAction = MeasurementActionType::none;
        releaseMeasurementWorkflow();
        setDeviceConfigurationLocked (false);
        updateActionButtons();
        updateStatus (juce::String::fromUTF8 ("오디오 장치가 연결 해제되거나 다시 시작되어 레벨 확인을 중지했습니다."));
        appendLog ("Level check stopped by the audio device lifecycle.");
    }

    if (isShowing())
    {
        updateInputDiagnostics();
        updateLiveMonitor();
        if(studioMode())syncStudio();
    }
    else if (! workActive)
        stopTimer();
}

void MeasurementComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &audioEngine.getDeviceManager())
    {
        appStateStore.saveAudioDeviceStateXml (audioEngine.serialiseDeviceState());
        if (measurementInputSelector != nullptr)
            measurementInputSelector->refresh();
        applyTheme();
        updateSummary();
        appendLog ("Audio device settings changed.");
        appendLog (describeActiveDevice());
        if (isOmnidirectionalMode()
            && omnidirectionalComponent != nullptr)
            omnidirectionalComponent->refreshChannelChoices();
        refreshPreferredContentSize();
    }
}

bool MeasurementComponent::isOmnidirectionalMode() const noexcept
{
    if (pageMode == PageMode::omnidirectionalOnly)
        return true;
    if (pageMode == PageMode::binauralOnly)
        return false;

    return measurementModeBox.getSelectedId() == 2;
}

void MeasurementComponent::updateMeasurementMode()
{
    if (audioEngine.isMeasurementWorkflowBusy())
    {
        if (runningAction != MeasurementActionType::none || measurementAnalysisInFlight)
            stopActiveAction();
        if (omnidirectionalComponent != nullptr && omnidirectionalComponent->isActionActive())
            omnidirectionalComponent->stopActiveAction();
    }

    const auto omni = isOmnidirectionalMode();
    resultsControls.setVisible (! omni);
    titleLabel.setText (omni ? juce::String::fromUTF8("무지향 측정") : juce::String::fromUTF8("양 귀 측정"),
                        juce::dontSendNotification);
    if (measurementInputSelector != nullptr)
        measurementInputSelector->setRequiredChannelCount (omni ? 1 : 2);
    if (omnidirectionalComponent != nullptr)
    {
        omnidirectionalComponent->setVisible (omni);
        if (omni)
            omnidirectionalComponent->refreshChannelChoices();
    }
    refreshPreferredContentSize();
    repaint();
}

} // namespace xtc
