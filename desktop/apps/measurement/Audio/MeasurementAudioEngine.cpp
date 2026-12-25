#include "Persistence/UxLabProfile.h"
#include "MeasurementAudioEngine.h"
#include "Persistence/AppStateStore.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
constexpr double requiredMeasurementSampleRateHz = 48000.0;

bool isRequiredMeasurementSampleRate (double sampleRate) noexcept
{
    return std::isfinite (sampleRate)
        && sampleRate == requiredMeasurementSampleRateHz;
}

bool applyRequiredMeasurementSampleRate (juce::AudioDeviceManager& manager, juce::String& error)
{
    auto* device = manager.getCurrentAudioDevice();
    if (device == nullptr)
    {
        error.clear();
        return true;
    }

    if (isRequiredMeasurementSampleRate (device->getCurrentSampleRate()))
        return true;

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    manager.getAudioDeviceSetup (setup);
    setup.sampleRate = requiredMeasurementSampleRateHz;
    // Changing the rate must not turn a default nobody chose into a saved choice.
    error = manager.setAudioDeviceSetup (setup, manager.createStateXml() != nullptr);
    if (error.isEmpty())
    {
        auto* reopenedDevice = manager.getCurrentAudioDevice();
        if (reopenedDevice == nullptr || ! isRequiredMeasurementSampleRate (reopenedDevice->getCurrentSampleRate()))
            error = juce::String::fromUTF8 ("선택한 오디오 장치를 48000 Hz로 열 수 없습니다.");
    }
    return error.isEmpty();
}

constexpr float nearFullScaleWarningThreshold = 0.99995f;
constexpr double maximumArmSilenceSeconds = 2.0;
constexpr int minimumLatestInputBlockCapacity = 8192;
constexpr int maxAudioDeviceInputChannels = 256;
constexpr int maxAudioDeviceOutputChannels = 256;
static_assert (std::atomic<std::uint32_t>::is_always_lock_free,
               "live monitor clip tracking must remain lock-free on the audio thread");

std::uintptr_t ownerToken (const void* owner) noexcept
{
    return reinterpret_cast<std::uintptr_t> (owner);
}

bool workflowLeaseAllows (std::uintptr_t leaseOwner, const void* caller) noexcept
{
    const auto callerToken = ownerToken (caller);
    return leaseOwner == 0 ? callerToken == 0 : leaseOwner == callerToken;
}

bool hasCaptureInputs (const float* const* inputChannelData,
                       int numInputChannels,
                       const std::array<int, 2>& inputChannels,
                       int inputChannelCount) noexcept
{
    if (inputChannelData == nullptr || inputChannelCount < 1 || inputChannelCount > 2)
        return false;

    if (inputChannelCount == 2 && inputChannels[0] == inputChannels[1])
        return false;

    for (int index = 0; index < inputChannelCount; ++index)
    {
        const auto channel = inputChannels[(size_t) index];
        if (channel < 0 || channel >= numInputChannels || inputChannelData[channel] == nullptr)
            return false;
    }

    return true;
}

bool hasOutputForAction (float* const* outputChannelData,
                         int numOutputChannels,
                         MeasurementActionType actionType,
                         int outputChannel,
                         const std::array<int, 2>& levelCheckOutputChannels,
                         int levelCheckOutputChannelCount,
                         const std::vector<MeasurementCaptureSegment>& captureSegments) noexcept
{
    if (outputChannelData == nullptr)
        return false;

    if (actionType == MeasurementActionType::levelCheck)
    {
        if (levelCheckOutputChannelCount < 1 || levelCheckOutputChannelCount > 2)
            return false;

        for (int index = 0; index < levelCheckOutputChannelCount; ++index)
        {
            const auto channel = levelCheckOutputChannels[(size_t) index];
            if (channel < 0 || channel >= numOutputChannels || outputChannelData[channel] == nullptr)
                return false;
        }

        return true;
    }

    if (actionType == MeasurementActionType::capture && ! captureSegments.empty())
    {
        for (const auto& segment : captureSegments)
        {
            for (const auto channel : segment.outputChannels)
                if (channel < 0 || channel >= numOutputChannels || outputChannelData[channel] == nullptr)
                    return false;
            if (segment.outputChannel < 0
                || segment.outputChannel >= numOutputChannels
                || outputChannelData[segment.outputChannel] == nullptr)
                return false;
        }
        return true;
    }

    return outputChannel >= 0
        && outputChannel < numOutputChannels
        && outputChannelData[outputChannel] != nullptr;
}

bool sampleBufferContainsOnlyFiniteSamples (const std::vector<float>& samples) noexcept
{
    for (const auto sample : samples)
        if (! std::isfinite (sample))
            return false;

    return true;
}

bool excitationSetContainsOnlyFiniteSamples (const std::array<std::vector<float>, 2>& excitationSignals) noexcept
{
    return sampleBufferContainsOnlyFiniteSamples (excitationSignals[0])
        && sampleBufferContainsOnlyFiniteSamples (excitationSignals[1]);
}

bool outputChannelIsAvailable (const juce::AudioIODevice& device,
                               MeasurementSignalRoute route,
                               int outputChannel,
                               int processorOutputChannelCount) noexcept
{
    if (route == MeasurementSignalRoute::processorOutput || route == MeasurementSignalRoute::processorCorrectedOutput)
        return juce::isPositiveAndBelow (outputChannel, processorOutputChannelCount);

    if (route == MeasurementSignalRoute::processorInput)
        return juce::isPositiveAndBelow (outputChannel, 2);

    return outputChannel >= 0 && device.getActiveOutputChannels()[outputChannel];
}

bool validateCaptureInputSelection (const juce::AudioIODevice& device,
                                    const std::array<int, 2>& inputChannels,
                                    int minimumChannelCount,
                                    int& inputChannelCount,
                                    juce::String& error)
{
    inputChannelCount = inputChannels[1] >= 0 ? 2 : 1;
    if (inputChannelCount < minimumChannelCount || inputChannelCount > 2
        || inputChannels[0] < 0
        || (inputChannelCount == 2 && inputChannels[0] == inputChannels[1]))
    {
        error = minimumChannelCount == 2
            ? juce::String::fromUTF8 ("서로 다른 마이크 입력 2개를 선택하세요.")
            : juce::String::fromUTF8 ("측정할 마이크 입력을 선택하세요.");
        return false;
    }

    const auto activeInputs = device.getActiveInputChannels();
    for (int index = 0; index < inputChannelCount; ++index)
    {
        const auto channel = inputChannels[(size_t) index];
        if (channel < 0 || ! activeInputs[channel])
        {
            error = juce::String::fromUTF8 ("선택한 마이크 입력이 꺼져 있습니다. 오디오 장치에서 입력을 켜세요.");
            return false;
        }
    }

    return true;
}

size_t latestInputBlockCapacityForDevice (juce::AudioIODevice& device) noexcept
{
    return (size_t) juce::jmax (minimumLatestInputBlockCapacity,
                                juce::jmax (1, device.getCurrentBufferSizeSamples()));
}

}

bool normaliseMeasurementCaptureTimeline (MeasurementCapturePlan& plan, juce::String& error)
{
    if(plan.purpose!=MeasurementExcitationPurpose::roomResponse&&plan.purpose!=MeasurementExcitationPurpose::deviceResponse)
    {error="Unknown excitation purpose.";return false;}
    if(plan.purpose==MeasurementExcitationPurpose::deviceResponse&&plan.route!=MeasurementSignalRoute::processorOutput
        &&plan.route!=MeasurementSignalRoute::deviceOutput)
    {error="Device response acquisition requires a raw physical output route.";return false;}
    if (plan.recordOnly)
    {
        if (!plan.segments.empty() || (plan.route != MeasurementSignalRoute::deviceOutput
                && plan.route != MeasurementSignalRoute::processorOutput)
            || plan.totalCaptureSamples <= 0 || plan.totalCaptureSamples > 48000 * 600)
        {
            error = "Record-only capture needs no playback segments, a raw output route, and a duration up to 10 minutes.";
            return false;
        }
        error.clear();
        return true;
    }
    if (plan.segments.empty())
    {
        error = "The segmented capture plan contains no playback segments.";
        return false;
    }

    if (plan.totalCaptureSamples <= 0)
    {
        error = "The requested capture length is invalid or unsupported.";
        return false;
    }

    std::sort (plan.segments.begin(), plan.segments.end(), [] (const auto& lhs, const auto& rhs)
    {
        return lhs.startSample < rhs.startSample;
    });

    auto previousEnd = 0;
    for (const auto& segment : plan.segments)
    {
        if (segment.signal.empty())
        {
            error = "A segmented measurement playback signal is empty.";
            return false;
        }

        if (! std::isfinite (segment.gainLinear)
            || ! sampleBufferContainsOnlyFiniteSamples (segment.signal))
        {
            error = "A segmented measurement playback signal or gain is invalid.";
            return false;
        }

        if ((! segment.outputChannels.empty() || segment.bypassOutputProcessing)
            && plan.route != MeasurementSignalRoute::processorCorrectedOutput)
        {
            error = "Grouped or raw-marker playback requires corrected-output capture.";
            return false;
        }
        if (! segment.outputChannelGains.empty()
            && (segment.outputChannelGains.size() != segment.outputChannels.size()
                || ! std::all_of (segment.outputChannelGains.begin(), segment.outputChannelGains.end(),
                                 [] (float gain) { return std::isfinite (gain) && gain >= 0.0f && gain <= 1.0f; })))
        {
            error = "Grouped capture gains must match outputs and be finite values from zero to one.";
            return false;
        }
        for (size_t index = 0; index < segment.outputChannels.size(); ++index)
            if (segment.outputChannels[index] < 0
                || std::find (segment.outputChannels.begin(), segment.outputChannels.begin() + (int) index,
                              segment.outputChannels[index]) != segment.outputChannels.begin() + (int) index)
            {
                error = "Grouped capture output channels must be distinct and non-negative.";
                return false;
            }
        const auto segmentEnd = (juce::int64) segment.startSample + (juce::int64) segment.signal.size();
        if (segment.outputChannel < 0
            || segment.startSample < 0
            || segment.startSample < previousEnd
            || segmentEnd > (juce::int64) plan.totalCaptureSamples)
        {
            error = "Segmented measurement playback ranges or output channels are invalid.";
            return false;
        }

        previousEnd = (int) segmentEnd;
    }

    error.clear();
    return true;
}

bool readMeasurementCaptureTimelineSample (
    const std::vector<MeasurementCaptureSegment>& segments,
    MeasurementCapturePlaybackCursor& cursor,
    int timelineSample,
    int& outputChannel,
    float& signalSample) noexcept
{
    outputChannel = -1;
    signalSample = 0.0f;
    if (timelineSample < 0)
        return false;

    while (cursor.segmentIndex < (int) segments.size())
    {
        const auto& segment = segments[(size_t) cursor.segmentIndex];
        const auto segmentEnd = segment.startSample + (int) segment.signal.size();
        if (timelineSample < segmentEnd)
            break;

        ++cursor.segmentIndex;
    }

    if (cursor.segmentIndex >= (int) segments.size())
        return false;

    const auto& segment = segments[(size_t) cursor.segmentIndex];
    if (timelineSample < segment.startSample)
        return false;

    outputChannel = segment.outputChannel;
    signalSample = segment.signal[(size_t) (timelineSample - segment.startSample)]
                 * segment.gainLinear;
    return true;
}

MeasurementAudioEngine::MeasurementAudioEngine()
{
    formatManager.registerBasicFormats();
}

MeasurementAudioEngine::MeasurementAudioEngine (ExternalProcessingTag)
    : ownsAudioCallback (false)
{
    formatManager.registerBasicFormats();
}

MeasurementAudioEngine::~MeasurementAudioEngine()
{
    stopTimer();
    if (measurementMicrophone != nullptr)
        measurementMicrophone->stop (-1);
    deviceRecovery.stop();
    cancelPendingUpdate();
    if (ownsAudioCallback)
        deviceManager.removeAudioCallback (this);
}

bool MeasurementAudioEngine::initialise (juce::String& error, const juce::String& savedDeviceStateXml)
{
    if (ux_lab::isReviewMode()) {error=disconnectedDeviceText();return false;}
    if (! ownsAudioCallback)
    {
        error = "An externally hosted measurement session cannot initialise its own audio device.";
        return false;
    }

    auto initialiseError = deviceManager.initialise (maxAudioDeviceInputChannels,
                                                     maxAudioDeviceOutputChannels,
                                                     nullptr,
                                                     true,
                                                     {},
                                                     nullptr);

    if (savedDeviceStateXml.isNotEmpty())
    {
        if (auto savedState = juce::parseXML (savedDeviceStateXml))
            initialiseError = deviceManager.initialise (maxAudioDeviceInputChannels,
                                                        maxAudioDeviceOutputChannels,
                                                        savedState.get(),
                                                        false,
                                                        {},
                                                        nullptr);
        else
            initialiseError = juce::String::fromUTF8 ("저장된 오디오 장치 설정을 읽을 수 없습니다.");
    }

    deviceRecovery.start();
    startTimer (500);
    if (initialiseError.isNotEmpty())
    {
        deviceManager.addAudioCallback (this);
        error = initialiseError;
        return false;
    }

    if (! applyRequiredMeasurementSampleRate (deviceManager, error))
    {
        // Keep lifecycle notifications connected while the rate guard mutes
        // this device, so a later supported selection recovers without restart.
        deviceManager.addAudioCallback (this);
        return false;
    }

    deviceManager.addAudioCallback (this);
    return true;
}


bool MeasurementAudioEngine::requestDeviceRecovery()
{
    if (! ownsAudioCallback || isMeasurementWorkflowBusy()) return false;
    manualRecoveryPending = true;
    startTimer (1);
    return true;
}

juce::String MeasurementAudioEngine::getDeviceRecoveryStatus() const
{
    return ownsAudioCallback ? deviceRecovery.getStatus() : "Managed by processor";
}

void MeasurementAudioEngine::failMeasurementForDeviceLoss()
{
    const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
    audioDeviceStopped();
}

void MeasurementAudioEngine::timerCallback()
{
    serviceMeasurementMicrophone();
    if (! ownsAudioCallback) { if (! independentMicrophoneSelected) stopTimer(); return; }
    startTimer (500);
    const auto mayReopen = ! isMeasurementWorkflowBusy();
    const auto manual = manualRecoveryPending && mayReopen;
    manualRecoveryPending = false;
    deviceRecovery.service (juce::Time::getMillisecondCounterHiRes(), mayReopen, manual);
    if (! deviceRecovery.isAudioAllowed() && isMeasurementCaptureActive())
        failMeasurementForDeviceLoss();
}

void MeasurementAudioEngine::attachToExternalDeviceManager (juce::AudioDeviceManager& manager)
{
    externalDeviceManager = &manager;
}

bool MeasurementAudioEngine::isProcessorIntegrated() const noexcept
{
    return externalDeviceManager != nullptr;
}

void MeasurementAudioEngine::setProcessorOutputChannelCount (int count)
{
    setProcessorOutputConfiguration (
        std::vector<OutputRole> ((size_t) juce::jlimit (0, 64, count),
                                 OutputRole::speaker));
}

void MeasurementAudioEngine::setProcessorOutputConfiguration (std::vector<OutputRole> roles)
{
    const auto count = (int) std::min<size_t> (roles.size(), processorOutputRoles.size());
    const juce::SpinLock::ScopedLockType lock (processorOutputRolesLock);
    processorOutputRoleCount = count;
    for (int i = 0; i < count; ++i)
        processorOutputRoles[(size_t) i] = roles[(size_t) i];
}

int MeasurementAudioEngine::getProcessorOutputChannelCount() const noexcept
{
    const juce::SpinLock::ScopedLockType lock (processorOutputRolesLock);
    return processorOutputRoleCount;
}

OutputRole MeasurementAudioEngine::getProcessorOutputRole (int outputIndex) const noexcept
{
    const juce::SpinLock::ScopedLockType lock (processorOutputRolesLock);
    return juce::isPositiveAndBelow (outputIndex, processorOutputRoleCount)
        ? processorOutputRoles[(size_t) outputIndex] : OutputRole::speaker;
}

bool MeasurementAudioEngine::isProcessorOutputTr (int outputIndex) const noexcept
{
    return isTrOutput (getProcessorOutputRole (outputIndex));
}

juce::AudioDeviceManager& MeasurementAudioEngine::getDeviceManager() noexcept
{
    return externalDeviceManager != nullptr ? *externalDeviceManager : deviceManager;
}

const juce::AudioDeviceManager& MeasurementAudioEngine::getDeviceManager() const noexcept
{
    return externalDeviceManager != nullptr ? *externalDeviceManager : deviceManager;
}

juce::AudioFormatManager& MeasurementAudioEngine::getFormatManager() noexcept
{
    return formatManager;
}

std::vector<LoopbackCaptureDevice> MeasurementAudioEngine::availableMeasurementMicrophones()
{
    if (ux_lab::isReviewMode()) return {};
    return WasapiLoopbackCapture::enumerateDevices (WasapiSourceKind::physicalCapture);
}

void MeasurementAudioEngine::attachMicrophonePreferences (AppStateStore& store)
{
    if (microphonePreferences != nullptr || isMeasurementWorkflowBusy()) return;
    const auto preference = store.loadMeasurementPreferences();
    const bool independent = preference.microphoneEndpointId.isNotEmpty();
    auto restoredCapture = independent && ! ux_lab::isReviewMode()
        ? std::make_unique<WasapiLoopbackCapture>() : nullptr;
    {
        const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
        if (isMeasurementWorkflowBusy()) return;
        microphonePreferences = &store;
        selectedMicrophoneId = preference.microphoneEndpointId;
        selectedMicrophoneName = preference.microphoneEndpointName;
        independentMicrophoneSelected = independent;
        measurementMicrophone = std::move (restoredCapture);
    }
    // Restoration preserves unavailable endpoint identity. Never enumerate and
    // silently replace it with a current/default microphone.
    if (! independentMicrophoneSelected || ux_lab::isReviewMode()) return;
    microphoneReopenPending.store (true, std::memory_order_release);
    startTimer (500);
}

juce::String MeasurementAudioEngine::setMeasurementMicrophone (const juce::String& endpointId)
{
    if (ux_lab::isReviewMode()) return disconnectedDeviceText();
    if (isMeasurementWorkflowBusy()) return juce::String::fromUTF8 ("측정 작업이 끝난 뒤 마이크를 변경하세요.");
    juce::String name;
    if (endpointId.isNotEmpty())
    {
        for (const auto& device : availableMeasurementMicrophones())
            if (device.id == endpointId) { name = device.name; break; }
        if (name.isEmpty()) return juce::String::fromUTF8 ("측정 마이크를 찾을 수 없습니다. 연결을 확인하세요.");
    }
    {
        const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
        if (isMeasurementWorkflowBusy()) return juce::String::fromUTF8 ("측정 작업이 끝난 뒤 마이크를 변경하세요.");
        // Close the start gate before releasing the consumer for producer join.
        microphoneReopenPending.store (true, std::memory_order_release);
        microphoneBlockValid = false;
    }
    // Never join a producer while its consumer is paused.
    if (measurementMicrophone != nullptr && ! measurementMicrophone->stop())
        return juce::String::fromUTF8 ("측정 마이크를 중지하지 못했습니다. 잠시 후 다시 시도하세요.");
    {
        const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
        selectedMicrophoneId = endpointId;
        selectedMicrophoneName = name;
        independentMicrophoneSelected = endpointId.isNotEmpty();
        microphoneBlockValid = false;
        microphoneBlockSerial = 0;
        microphoneControlError.clear();
        if (independentMicrophoneSelected && measurementMicrophone == nullptr)
            measurementMicrophone = std::make_unique<WasapiLoopbackCapture>();
    }
    audioDeviceLifecycleGeneration.fetch_add (1, std::memory_order_acq_rel);
    if (microphonePreferences != nullptr)
    {
        auto preference = microphonePreferences->loadMeasurementPreferences();
        preference.microphoneEndpointId = selectedMicrophoneId;
        preference.microphoneEndpointName = selectedMicrophoneName;
        microphonePreferences->saveMeasurementPreferences (preference);
    }
    microphoneReopenPending.store (independentMicrophoneSelected, std::memory_order_release);
    if (independentMicrophoneSelected) { startTimer (500); serviceMeasurementMicrophone(); }
    return microphoneControlError;
}

juce::String MeasurementAudioEngine::measurementMicrophoneId() const { return selectedMicrophoneId; }

juce::String MeasurementAudioEngine::measurementMicrophoneName() const
{
    if (independentMicrophoneSelected) return selectedMicrophoneName.isNotEmpty()
        ? selectedMicrophoneName : juce::String::fromUTF8 ("저장된 측정 마이크");
    if (const auto* device = getDeviceManager().getCurrentAudioDevice())
        return primaryInputName (getDeviceManager().getAudioDeviceSetup().inputDeviceName, device->getName());
    return juce::String::fromUTF8 ("주 오디오 장치 입력");
}

bool MeasurementAudioEngine::measurementUsesSeparateClocks() const
{
    if (independentMicrophoneSelected) return true;
    const auto setup = getDeviceManager().getAudioDeviceSetup();
    return usesSeparateDeviceClocks (getDeviceManager().getCurrentAudioDeviceType(), setup.inputDeviceName, setup.outputDeviceName);
}

bool MeasurementAudioEngine::inputSharesOutputClock (const juce::String& deviceType, const juce::String& input, const juce::String& output)
{
    if (input.isEmpty() || output.isEmpty() || input == output || deviceType.equalsIgnoreCase ("ASIO")) return true;
    if (usesSeparateDeviceClocks (deviceType, input, output)) return false;
    const auto interfaceName = [] (const juce::String& endpoint) -> juce::String
    {
        const auto name = endpoint.trimEnd();
        if (! name.endsWithChar (')')) return {};
        int depth = 0;
        for (int i = name.length(); --i >= 0;)
        {
            if (name[i] == ')') ++depth;
            else if (name[i] == '(' && --depth == 0)
            {
                const auto text = name.substring (i + 1, name.length() - 1).trim();
                // JUCE numbers repeated names; that number does not identify an interface.
                return text.containsOnly ("0123456789") ? juce::String() : text;
            }
        }
        return {};
    };
    const auto name = interfaceName (input);
    return name.isNotEmpty() && name == interfaceName (output);
}

bool MeasurementAudioEngine::measurementSharesOneClock() const
{
    if (independentMicrophoneSelected) return false;
    const auto setup = getDeviceManager().getAudioDeviceSetup();
    return inputSharesOutputClock (getDeviceManager().getCurrentAudioDeviceType(), setup.inputDeviceName, setup.outputDeviceName);
}

juce::String MeasurementAudioEngine::separateClockNotice() const
{
    if (! measurementUsesSeparateClocks()) return {};
    return juce::String::fromUTF8 ("입력과 출력이 서로 다른 장치라 시계가 다릅니다. 측정음 앞뒤의 표식 신호로 시간 차이를 보정합니다. "
                                   "입력과 출력이 함께 있는 장치 하나를 쓰면 더 정확합니다.");
}

juce::String MeasurementAudioEngine::measurementMicrophoneStatus() const
{
    if (! independentMicrophoneSelected) return juce::String::fromUTF8 ("주 오디오 장치 입력");
    if (microphoneControlError.isNotEmpty()) return microphoneControlError;
    if (measurementMicrophone == nullptr) return ux_lab::isReviewMode() ? disconnectedDeviceText()
        : juce::String::fromUTF8 ("측정 마이크가 준비되지 않았습니다.");
    const auto status = measurementMicrophone->getDiagnostics();
    if (status.lastError.isNotEmpty()) return status.lastError;
    return measurementMicrophone->measurementStreamReady() ? juce::String::fromUTF8 ("측정 마이크 준비됨 · 48000 Hz")
                                                           : juce::String::fromUTF8 ("측정 마이크 연결·버퍼 준비 중");
}

juce::BigInteger MeasurementAudioEngine::measurementInputMask() const
{
    if (! independentMicrophoneSelected)
    {
        if (const auto* device = getDeviceManager().getCurrentAudioDevice()) return device->getActiveInputChannels();
        return {};
    }
    juce::BigInteger mask;
    const auto count = measurementMicrophone != nullptr ? measurementMicrophone->getCapturedChannelCount() : 0;
    if (count > 0) mask.setRange (0, count, true);
    return mask;
}

juce::StringArray MeasurementAudioEngine::measurementInputNames() const
{
    if (! independentMicrophoneSelected)
    {
        if (auto* device = getDeviceManager().getCurrentAudioDevice()) return device->getInputChannelNames();
        return {};
    }
    juce::StringArray names;
    const auto count = measurementMicrophone != nullptr ? measurementMicrophone->getCapturedChannelCount() : 0;
    for (int channel = 0; channel < count; ++channel)
        names.add (selectedMicrophoneName + juce::String::fromUTF8 (" · ") + juce::String (channel + 1));
    return names;
}

bool MeasurementAudioEngine::validateMeasurementInputs (const std::array<int, 2>& inputs,
                                                        int& count, juce::String& error) const
{
    if (microphoneReopenPending.load (std::memory_order_acquire))
    { error = juce::String::fromUTF8 ("측정 마이크 연결을 준비하고 있습니다. 잠시 후 다시 시도하세요."); return false; }
    if (! independentMicrophoneSelected)
    {
        if (const auto* device = getDeviceManager().getCurrentAudioDevice())
            return validateCaptureInputSelection (*device, inputs, 1, count, error);
        error = juce::String::fromUTF8 ("활성 오디오 장치가 없습니다. 오디오 장치를 선택하세요.");
        return false;
    }
    if (measurementMicrophone == nullptr || ! measurementMicrophone->measurementStreamReady()
        || microphoneReopenPending.load (std::memory_order_acquire))
    { error = measurementMicrophoneStatus(); return false; }
    count = inputs[1] >= 0 ? 2 : 1;
    const auto mask = measurementInputMask();
    if (inputs[0] < 0 || (count == 2 && inputs[0] == inputs[1])
        || ! mask[inputs[0]] || (count == 2 && ! mask[inputs[1]]))
    { error = juce::String::fromUTF8 ("측정 마이크에서 사용 가능한 서로 다른 입력 채널을 선택하세요."); return false; }
    return true;
}

void MeasurementAudioEngine::serviceMeasurementMicrophone()
{
    if (ux_lab::isReviewMode()) return;
    if (! microphoneReopenPending.load (std::memory_order_acquire)
        || measurementActive.load (std::memory_order_acquire)) return;
    if (measurementMicrophone != nullptr && ! measurementMicrophone->stop())
    { microphoneControlError = juce::String::fromUTF8 ("측정 마이크 중지 대기 중"); return; }
    const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
    microphoneBlockValid = false;
    microphoneBlockSerial = 0;
    microphoneReopenPending.store (false, std::memory_order_release);
    if (! independentMicrophoneSelected || measurementMicrophone == nullptr) return;
    auto* device = getDeviceManager().getCurrentAudioDevice();
    if (device == nullptr || ! diagnosticDeviceRunning.load (std::memory_order_acquire))
    { microphoneControlError = juce::String::fromUTF8 ("주 출력 장치가 시작되면 측정 마이크를 연결합니다."); return; }
    if (! isRequiredMeasurementSampleRate (device->getCurrentSampleRate()))
    { microphoneControlError = juce::String::fromUTF8 ("측정 마이크와 주 출력 장치는 48000 Hz가 필요합니다."); return; }
    const auto samples = juce::jmax (minimumLatestInputBlockCapacity, device->getCurrentBufferSizeSamples());
    microphoneBlock.setSize (WasapiLoopbackCapture::maximumCapturedChannels, samples);
    microphoneBlock.clear();
    microphoneControlError.clear();
    const auto callbackMs = 1000.0 * device->getCurrentBufferSizeSamples() / device->getCurrentSampleRate();
    measurementMicrophone->start (selectedMicrophoneId, requiredMeasurementSampleRateHz,
                                  40.0, juce::jmax (40.0, callbackMs * 3.0), callbackMs,
                                  microphoneControlError, WasapiSourceKind::measurementCapture);
}

juce::String MeasurementAudioEngine::serialiseDeviceState() const
{
    if (auto state = ownsAudioCallback ? deviceRecovery.createStateXml() : getDeviceManager().createStateXml())
        return state->toString();

    return {};
}

bool MeasurementAudioEngine::applyDeviceStateXml (const juce::String& stateXml, juce::String& error)
{
    if (stateXml.isEmpty())
    {
        error.clear();
        return true;
    }

    auto xml = juce::parseXML (stateXml);

    if (xml == nullptr)
    {
        error = juce::String::fromUTF8 ("저장된 오디오 장치 설정을 읽을 수 없습니다.");
        return false;
    }

    if (! ownsAudioCallback)
    {
        error = "Processor-integrated device state is managed by SPARC DSP Preferences.";
        return false;
    }

    error = deviceManager.initialise (maxAudioDeviceInputChannels,
                                      maxAudioDeviceOutputChannels,
                                      xml.get(),
                                      true,
                                      {},
                                      nullptr);
    return error.isEmpty() && applyRequiredMeasurementSampleRate (deviceManager, error);
}

bool MeasurementAudioEngine::startMeasurementLevelCheck (const std::array<std::vector<float>, 2>& excitationSignals,
                                                         MeasurementLevelCheckTarget target,
                                                         float playbackGainLinear,
                                                         juce::String& error,
                                                         std::array<int, 2> inputChannels,
                                                         const void* workflowOwner)
{
    if((target.purpose!=MeasurementExcitationPurpose::roomResponse&&target.purpose!=MeasurementExcitationPurpose::deviceResponse)
        ||(target.purpose==MeasurementExcitationPurpose::deviceResponse&&target.route!=MeasurementSignalRoute::processorOutput
            &&target.route!=MeasurementSignalRoute::deviceOutput))
    {error="Device response level check requires a raw physical output route.";return false;}
    auto& activeManager = getDeviceManager();
    auto* device = const_cast<juce::AudioIODevice*> (activeManager.getCurrentAudioDevice());

    if (device == nullptr)
    {
        error = juce::String::fromUTF8 ("활성 오디오 장치가 없습니다. 오디오 장치를 선택하세요.");
        return false;
    }

    if (! isRequiredMeasurementSampleRate (device->getCurrentSampleRate()))
    {
        error = juce::String::fromUTF8 ("측정은 48 kHz에서만 됩니다. 오디오 장치의 샘플레이트를 48000 Hz로 바꾸세요.");
        return false;
    }

    if (! std::isfinite (playbackGainLinear))
    {
        error = "The measurement playback gain is invalid.";
        return false;
    }

    if (target.outputChannelCount < 1 || target.outputChannelCount > 2)
    {
        error = "A level check requires one or two explicit output channels.";
        return false;
    }

    for (int index = 0; index < target.outputChannelCount; ++index)
    {
        if (target.outputChannels[(size_t) index] < 0)
        {
            error = "The level-check output channel is invalid.";
            return false;
        }
    }

    if (target.outputChannelCount == 2 && target.outputChannels[0] == target.outputChannels[1])
    {
        error = "The level-check output channels must be distinct.";
        return false;
    }

    const auto hasAnySignal = ! excitationSignals[0].empty() || ! excitationSignals[1].empty();

    if (! hasAnySignal)
    {
        error = "The excitation signal is empty.";
        return false;
    }

    auto outputRouteIsValid = true;
    for (int index = 0; index < target.outputChannelCount; ++index)
        outputRouteIsValid = outputRouteIsValid
            && outputChannelIsAvailable (
                *device,
                target.route,
                target.outputChannels[(size_t) index],
                getProcessorOutputChannelCount());
    if (! outputRouteIsValid)
    {
        error = juce::String::fromUTF8 ("선택한 출력이 꺼져 있습니다. 오디오 장치에서 출력을 켜세요.");
        return false;
    }

    auto inputChannelCount = 0;
    if (! validateMeasurementInputs (inputChannels, inputChannelCount, error))
        return false;

    if (! excitationSetContainsOnlyFiniteSamples (excitationSignals))
    {
        error = "The excitation signal contains non-finite samples.";
        return false;
    }

    MeasurementState newState;
    newState.active = true;
    newState.actionType = MeasurementActionType::levelCheck;
    newState.signalRoute = target.route;
    newState.purpose = target.purpose;
    newState.outputChannel = target.outputChannels[0];
    newState.levelCheckOutputChannels = target.outputChannels;
    newState.levelCheckOutputChannelCount = target.outputChannelCount;
    newState.inputChannels = inputChannels;
    newState.inputChannelCount = inputChannelCount;
    newState.playbackGainLinear = playbackGainLinear;
    newState.sampleRate = device->getCurrentSampleRate();
    newState.measurementMicrophoneId = measurementMicrophoneId();
    newState.separateClocks = measurementUsesSeparateClocks();
    newState.measurementMicrophoneName = measurementMicrophoneName();
    newState.microphoneDiscontinuityBaseline = measurementMicrophone != nullptr
        ? measurementMicrophone->measurementDiscontinuityCount() : 0;
    newState.excitationSignals = excitationSignals;
    for(int channel=0;channel<target.outputChannelCount;++channel)
    {
        const float trim=juce::Decibels::decibelsToGain((float)measurementTrimDbForRoute(target.route,target.outputChannels[(size_t)channel]));
        if(playbackGainLinear*trim>1.f){error=juce::String::fromUTF8 ("재생 게인과 채널 레벨을 더한 값이 0 dBFS를 넘습니다. 하나를 낮추세요.");return false;}
        for(auto& sample:newState.excitationSignals[(size_t)channel])sample*=trim;
    }

    const juce::ScopedLock lock (activeManager.getAudioCallbackLock());
    if(processorPresetTransactionProvider && processorPresetTransactionProvider())
    { error=juce::String::fromUTF8 ("소리 설정을 바꾸는 중입니다. 잠시 뒤 다시 측정하세요."); return false; }


    if (! workflowLeaseAllows (
            measurementWorkflowOwner.load (std::memory_order_acquire), workflowOwner))
    {
        error = juce::String::fromUTF8 ("다른 측정이 진행 중입니다. 완료하거나 취소한 뒤 다시 시작하세요.");
        return false;
    }

    if (measurementState.active
        || measurementState.completionPending
        || measurementPostProcessingOwner.load (std::memory_order_acquire) != 0)
    {
        error = juce::String::fromUTF8 ("이미 측정이 진행 중입니다.");
        return false;
    }

    if (! validateMeasurementInputs (inputChannels, inputChannelCount, error)) return false;
    newState.microphoneDiscontinuityBaseline = measurementMicrophone != nullptr
        ? measurementMicrophone->measurementDiscontinuityCount() : 0;
    diagnosticCompletionReason.store ((int) CompletionReason::none, std::memory_order_release);
    diagnosticCaptureSamples.store (0, std::memory_order_release);
    diagnosticPlaybackSamples.store (0, std::memory_order_release);
    diagnosticCaptureTotal.store (newState.totalSamples, std::memory_order_release);
    if(newState.purpose==MeasurementExcitationPurpose::roomResponse&&newState.signalRoute!=MeasurementSignalRoute::deviceOutput
        &&processorResponseCalibrationIdentityProvider)
        newState.responseCalibrationIdentity=processorResponseCalibrationIdentityProvider();
    measurementState = std::move (newState);
    measurementSessionGeneration.fetch_add (1, std::memory_order_acq_rel);
    liveMonitorInputChannel0.store (inputChannels[0], std::memory_order_release);
    liveMonitorInputChannel1.store (inputChannels[1], std::memory_order_release);
    measurementActive.store (true, std::memory_order_release);
    measurementSessionBusy.store (true, std::memory_order_release);
    activeActionType.store ((int) MeasurementActionType::levelCheck, std::memory_order_release);
    activeSignalRoute.store ((int) target.route, std::memory_order_release);
    activeExcitationPurpose.store((int)target.purpose,std::memory_order_release);
    error.clear();
    return true;
}

bool MeasurementAudioEngine::startMeasurementCapture (const std::vector<float>& excitationSignal,
                                                      int outputChannel,
                                                      int captureTailSamples,
                                                      int armSilenceSamples,
                                                      float playbackGainLinear,
                                                      MeasurementCompletionCallback callback,
                                                      juce::String& error,
                                                      std::array<int, 2> inputChannels,
                                                      MeasurementSignalRoute route,
                                                      const void* workflowOwner)
{
    const auto totalSamples64 = (juce::int64) excitationSignal.size() + (juce::int64) juce::jmax (0, captureTailSamples);
    if (totalSamples64 <= 0 || totalSamples64 > (juce::int64) std::numeric_limits<int>::max())
    {
        error = "The requested capture length is invalid or unsupported.";
        return false;
    }

    MeasurementCapturePlan plan;
    plan.route = route;
    plan.segments.push_back ({ outputChannel, 0, excitationSignal, 1.0f });
    plan.totalCaptureSamples = (int) totalSamples64;
    plan.armSilenceSamples = armSilenceSamples;
    plan.gainLinear = playbackGainLinear;
    plan.inputChannels = inputChannels;
    return startSegmentedMeasurementCapture (
        std::move (plan), std::move (callback), error, workflowOwner);
}

bool MeasurementAudioEngine::startSegmentedMeasurementCapture (MeasurementCapturePlan plan,
                                                               MeasurementCompletionCallback callback,
                                                               juce::String& error,
                                                               const void* workflowOwner)
{
    auto& activeManager = getDeviceManager();
    auto* device = const_cast<juce::AudioIODevice*> (activeManager.getCurrentAudioDevice());

    if (device == nullptr)
    {
        error = juce::String::fromUTF8 ("활성 오디오 장치가 없습니다. 오디오 장치를 선택하세요.");
        return false;
    }

    const auto sampleRate = device->getCurrentSampleRate();
    if (! isRequiredMeasurementSampleRate (sampleRate))
    {
        error = juce::String::fromUTF8 ("측정은 48 kHz에서만 됩니다. 오디오 장치의 샘플레이트를 48000 Hz로 바꾸세요.");
        return false;
    }

    if (! std::isfinite (plan.gainLinear))
    {
        error = "The measurement playback gain is invalid.";
        return false;
    }

    if(plan.applyChannelMeasurementTrims&&!plan.recordOnly)
        for(auto& segment:plan.segments)
        {
            // Simultaneous corrected verification keeps its authored routing weights.
            // Independent trims are only invertible for separate source captures.
            if(segment.outputChannels.empty())
                segment.gainLinear*=juce::Decibels::decibelsToGain((float)measurementTrimDbForRoute(plan.route,segment.outputChannel));
            const double gain=segment.gainLinear*plan.gainLinear;
            if(!std::isfinite(gain)||gain<1.e-6||gain>1.0)
            {error=juce::String::fromUTF8 ("재생 게인과 채널 레벨을 더한 값이 0 dBFS를 넘습니다. 하나를 낮추세요.");return false;}
        }
    if (! normaliseMeasurementCaptureTimeline (plan, error))
        return false;

    if (isProcessorIntegrated() && plan.route == MeasurementSignalRoute::deviceOutput)
    {
        error = "Integrated capture uses the processor hardware-output route.";
        return false;
    }

    auto inputChannelCount = 0;
    if (! validateMeasurementInputs (plan.inputChannels, inputChannelCount, error))
        return false;

    if (plan.route == MeasurementSignalRoute::processorCorrectedOutput && ! isProcessorIntegrated())
    {
        error = "Corrected verification requires the integrated processor.";
        return false;
    }
    for (const auto& segment : plan.segments)
    {
        for (const auto channel : segment.outputChannels)
            if (! outputChannelIsAvailable (*device, plan.route, channel, getProcessorOutputChannelCount()))
            {
                error = "A grouped verification output is unavailable.";
                return false;
            }
        if (! outputChannelIsAvailable (*device,
                                        plan.route,
                                        segment.outputChannel,
                                        getProcessorOutputChannelCount()))
        {
            error = juce::String::fromUTF8 ("선택한 출력이 꺼져 있습니다. 오디오 장치에서 출력을 켜세요.");
            return false;
        }

    }

    const auto maximumArmSilenceSamples = (int) std::round (sampleRate * maximumArmSilenceSeconds);
    const auto safeArmSilenceSamples = juce::jlimit (0,
                                                    juce::jmax (0, maximumArmSilenceSamples),
                                                    plan.armSilenceSamples);

    MeasurementState newState;
    newState.active = true;
    newState.actionType = MeasurementActionType::capture;
    newState.signalRoute = plan.route;
    newState.purpose = plan.purpose;
    newState.recordOnly = plan.recordOnly;
    newState.outputChannel = plan.recordOnly ? -1 : plan.segments.front().outputChannel;
    newState.inputChannels = plan.inputChannels;
    newState.measurementMicrophoneId = measurementMicrophoneId();
    newState.separateClocks = measurementUsesSeparateClocks();
    newState.measurementMicrophoneName = measurementMicrophoneName();
    newState.microphoneDiscontinuityBaseline = measurementMicrophone != nullptr
        ? measurementMicrophone->measurementDiscontinuityCount() : 0;
    newState.inputChannelCount = inputChannelCount;
    newState.captureSegments = std::move (plan.segments);
    if (plan.route == MeasurementSignalRoute::processorCorrectedOutput)
        newState.rawReferenceMask.assign (latestInputBlockCapacityForDevice (*device), 0);
    newState.playbackGainLinear = plan.gainLinear;
    newState.sampleRate = sampleRate;
    newState.totalSamples = plan.totalCaptureSamples;
    newState.armSilenceSamplesRemaining = safeArmSilenceSamples;
    newState.recordedInputs[0].assign ((size_t) newState.totalSamples, 0.0f);
    if (inputChannelCount == 2)
        newState.recordedInputs[1].assign ((size_t) newState.totalSamples, 0.0f);
    newState.callback = std::move (callback);

    const juce::ScopedLock lock (activeManager.getAudioCallbackLock());
    if(processorPresetTransactionProvider && processorPresetTransactionProvider())
    { error=juce::String::fromUTF8 ("소리 설정을 바꾸는 중입니다. 잠시 뒤 다시 측정하세요."); return false; }


    if (! workflowLeaseAllows (
            measurementWorkflowOwner.load (std::memory_order_acquire), workflowOwner))
    {
        error = juce::String::fromUTF8 ("다른 측정이 진행 중입니다. 완료하거나 취소한 뒤 다시 시작하세요.");
        return false;
    }

    if (measurementState.active
        || measurementState.completionPending
        || measurementPostProcessingOwner.load (std::memory_order_acquire) != 0)
    {
        error = juce::String::fromUTF8 ("이미 측정이 진행 중입니다.");
        return false;
    }

    if (! validateMeasurementInputs (plan.inputChannels, inputChannelCount, error)) return false;
    newState.microphoneDiscontinuityBaseline = measurementMicrophone != nullptr
        ? measurementMicrophone->measurementDiscontinuityCount() : 0;
    diagnosticCompletionReason.store ((int) CompletionReason::none, std::memory_order_release);
    diagnosticCaptureSamples.store (0, std::memory_order_release);
    diagnosticPlaybackSamples.store (0, std::memory_order_release);
    diagnosticCaptureTotal.store (newState.totalSamples, std::memory_order_release);
    measurementState = std::move (newState);
    measurementSessionGeneration.fetch_add (1, std::memory_order_acq_rel);
    if(measurementState.purpose==MeasurementExcitationPurpose::roomResponse&&measurementState.signalRoute!=MeasurementSignalRoute::deviceOutput
        &&processorResponseCalibrationIdentityProvider)
        measurementState.responseCalibrationIdentity=processorResponseCalibrationIdentityProvider();
    liveMonitorInputChannel0.store (plan.inputChannels[0], std::memory_order_release);
    liveMonitorInputChannel1.store (plan.inputChannels[1], std::memory_order_release);
    measurementActive.store (true, std::memory_order_release);
    measurementSessionBusy.store (true, std::memory_order_release);
    activeActionType.store ((int) MeasurementActionType::capture, std::memory_order_release);
    activeSignalRoute.store ((int) plan.route, std::memory_order_release);
    activeExcitationPurpose.store((int)plan.purpose,std::memory_order_release);
    error.clear();
    return true;
}

bool MeasurementAudioEngine::cancelMeasurementCapture (const void* workflowOwner)
{
    const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
    if (! workflowLeaseAllows (
            measurementWorkflowOwner.load (std::memory_order_acquire), workflowOwner))
        return false;

    if (measurementState.active)
    {
        diagnosticCompletionReason.store ((int) CompletionReason::cancelled, std::memory_order_release);
        diagnosticCaptureSamples.store (measurementState.writePosition, std::memory_order_release);
        diagnosticPlaybackSamples.store (measurementState.playbackPosition, std::memory_order_release);
    }
    measurementState = {};
    measurementActive.store (false, std::memory_order_release);
    measurementSessionBusy.store (false, std::memory_order_release);
    activeActionType.store ((int) MeasurementActionType::none, std::memory_order_release);
    activeSignalRoute.store ((int) MeasurementSignalRoute::deviceOutput, std::memory_order_release);
    return true;
}

bool MeasurementAudioEngine::isMeasurementCaptureActive() const noexcept
{
    return measurementActive.load (std::memory_order_acquire);
}

bool MeasurementAudioEngine::isMeasurementSessionBusy() const noexcept
{
    return measurementSessionBusy.load (std::memory_order_acquire);
}

bool MeasurementAudioEngine::beginMeasurementWorkflow (const void* owner) noexcept
{
    const auto token = ownerToken (owner);
    if (token == 0)
        return false;

    const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
    if(processorPresetTransactionProvider && processorPresetTransactionProvider()) return false;
    if (microphoneReopenPending.load (std::memory_order_acquire)) return false;
    const auto currentOwner = measurementWorkflowOwner.load (std::memory_order_acquire);
    if (currentOwner == token)
        return true;
    if (currentOwner != 0
        || measurementState.active
        || measurementState.completionPending
        || measurementSessionBusy.load (std::memory_order_acquire)
        || measurementPostProcessingOwner.load (std::memory_order_acquire) != 0)
        return false;

    measurementWorkflowOwner.store (token, std::memory_order_release);
    measurementSessionGeneration.fetch_add (1, std::memory_order_acq_rel);
    return true;
}

bool MeasurementAudioEngine::endMeasurementWorkflow (const void* owner) noexcept
{
    const auto token = ownerToken (owner);
    if (token == 0)
        return false;

    const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
    if (measurementWorkflowOwner.load (std::memory_order_acquire) != token
        || measurementState.active
        || measurementState.completionPending
        || measurementSessionBusy.load (std::memory_order_acquire)
        || measurementPostProcessingOwner.load (std::memory_order_acquire) != 0)
        return false;

    measurementWorkflowOwner.store (0, std::memory_order_release);
    return true;
}

bool MeasurementAudioEngine::isMeasurementWorkflowOwnedBy (const void* owner) const noexcept
{
    const auto token = ownerToken (owner);
    return token != 0
        && measurementWorkflowOwner.load (std::memory_order_acquire) == token;
}

bool MeasurementAudioEngine::isMeasurementWorkflowBusy() const noexcept
{
    return measurementWorkflowOwner.load (std::memory_order_acquire) != 0
        || isMeasurementSessionBusy()
        || measurementPostProcessingOwner.load (std::memory_order_acquire) != 0;
}

bool MeasurementAudioEngine::beginMeasurementPostProcessing (const void* owner) noexcept
{
    const auto token = ownerToken (owner);
    if (token == 0)
        return false;

    const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
    const auto workflowOwner = measurementWorkflowOwner.load (std::memory_order_acquire);
    if (workflowOwner != 0 && workflowOwner != token)
        return false;
    if (measurementState.active || measurementState.completionPending)
        return false;

    auto expected = std::uintptr_t { 0 };
    if (measurementPostProcessingOwner.compare_exchange_strong (
            expected, token, std::memory_order_acq_rel, std::memory_order_acquire))
        return true;
    return expected == token;
}

void MeasurementAudioEngine::endMeasurementPostProcessing (const void* owner) noexcept
{
    auto expected = reinterpret_cast<std::uintptr_t> (owner);
    if (expected == 0)
        return;
    measurementPostProcessingOwner.compare_exchange_strong (
        expected, 0, std::memory_order_acq_rel, std::memory_order_acquire);
}

std::uint64_t MeasurementAudioEngine::getMeasurementSessionGeneration() const noexcept
{
    return measurementSessionGeneration.load (std::memory_order_acquire);
}

std::uint64_t MeasurementAudioEngine::getAudioDeviceLifecycleGeneration() const noexcept
{
    return audioDeviceLifecycleGeneration.load (std::memory_order_acquire);
}

MeasurementActionType MeasurementAudioEngine::getMeasurementActionType() const noexcept
{
    return (MeasurementActionType) activeActionType.load (std::memory_order_acquire);
}

MeasurementSignalRoute MeasurementAudioEngine::getMeasurementSignalRoute() const noexcept
{
    return (MeasurementSignalRoute) activeSignalRoute.load (std::memory_order_acquire);
}

bool MeasurementAudioEngine::getLatestMeasurementInputBlocks (std::array<std::vector<float>, 2>& blocks,
                                                              double& sampleRate,
                                                              MeasurementActionType& actionType,
                                                              std::array<float, 2>& peakAbs,
                                                              std::array<bool, 2>& clipLatched) const
{
    const juce::SpinLock::ScopedTryLockType lock (previewLock);

    if (! lock.isLocked())
        return false;

    const auto sampleCount = juce::jlimit (0,
                                            (int) latestInputPreview.blocks[0].size(),
                                            latestInputPreview.sampleCount);
    for (int channel = 0; channel < 2; ++channel)
    {
        const auto copyCount = juce::jmin (sampleCount, (int) latestInputPreview.blocks[(size_t) channel].size());
        blocks[(size_t) channel].assign (latestInputPreview.blocks[(size_t) channel].begin(),
                                          latestInputPreview.blocks[(size_t) channel].begin() + copyCount);
    }

    sampleRate = latestInputPreview.sampleRate;
    actionType = latestInputPreview.actionType;
    peakAbs = latestInputPreview.peakAbs;
    clipLatched = latestInputPreview.clipLatched;
    return sampleCount > 0;
}

void MeasurementAudioEngine::observeHardwareInput (const float* const* inputs,
                                                     int channels, int samples, bool programLoopback) noexcept
{
    const auto serial = hardwareCallbackCount.fetch_add (1, std::memory_order_relaxed) + 1;
    if (independentMicrophoneSelected)
    {
        microphoneBlockSerial = serial;
        microphoneBlockSamples = samples;
        microphoneBlockChannels = 0;
        microphoneBlockValid = false;
        if (measurementMicrophone != nullptr && samples > 0 && samples <= microphoneBlock.getNumSamples()
            && ! microphoneReopenPending.load (std::memory_order_acquire))
        {
            const auto before = measurementMicrophone->measurementDiscontinuityCount();
            measurementMicrophone->readInto (microphoneBlock, samples,
                                              measurementActive.load (std::memory_order_acquire));
            microphoneBlockValid = measurementMicrophone->measurementStreamReady()
                && before == measurementMicrophone->measurementDiscontinuityCount();
            if (microphoneBlockValid) microphoneBlockChannels = measurementMicrophone->getCapturedChannelCount();
        }
        inputs = microphoneBlockValid ? microphoneBlock.getArrayOfReadPointers() : nullptr;
        channels = microphoneBlockChannels;
        programLoopback = false;
    }
    InputDiagnostics next;
    next.callbackCount = serial;
    next.programLoopback = programLoopback;
    next.callbackChannels = channels;
    next.callbackSamples = samples;
    next.selectedChannels = measurementActive.load (std::memory_order_acquire) && measurementState.active
        ? measurementState.inputChannels
        : std::array<int, 2> { liveMonitorInputChannel0.load (std::memory_order_acquire),
                              liveMonitorInputChannel1.load (std::memory_order_acquire) };
    for (size_t logical = 0; logical < next.selectedChannels.size(); ++logical)
    {
        const auto physical = next.selectedChannels[logical];
        auto slot = inputChannelMappingPrepared && ! independentMicrophoneSelected ? -1 : physical;
        if (inputChannelMappingPrepared && ! independentMicrophoneSelected)
            for (int i = 0; i < preparedInputChannelCount; ++i)
                if (callbackInputPhysicalChannels[(size_t) i] == physical)
                {
                    slot = i;
                    break;
                }
        next.available[logical] = inputs != nullptr && slot >= 0 && slot < channels
                                  && inputs[slot] != nullptr && samples > 0;
        if (! next.available[logical])
            continue;
        double sum = 0.0;
        for (int i = 0; i < samples; ++i)
        {
            const auto value = inputs[slot][i];
            if (! std::isfinite (value))
            {
                ++next.nonFiniteSamples[logical];
                continue;
            }
            next.peakAbs[logical] = juce::jmax (next.peakAbs[logical], std::abs (value));
            sum += (double) value * value;
        }
        next.rmsLinear[logical] = (float) std::sqrt (sum / samples);
    }
    const juce::SpinLock::ScopedTryLockType lock (inputDiagnosticsLock);
    if (lock.isLocked())
        rawInputDiagnostics = next;
}

bool MeasurementAudioEngine::getInputDiagnostics (InputDiagnostics& result) const noexcept
{
    const juce::SpinLock::ScopedTryLockType lock (inputDiagnosticsLock);
    if (! lock.isLocked())
        return false;
    result = rawInputDiagnostics;
    // callbackCount belongs to the coherent raw snapshot. If publication is
    // skipped, it must not make old raw levels appear newly arrived.
    result.measurementBlockCount = measurementBlockCount.load (std::memory_order_acquire);
    result.previewCount = previewCount.load (std::memory_order_acquire);
    result.lifecycleGeneration = getAudioDeviceLifecycleGeneration();
    result.deviceRunning = diagnosticDeviceRunning.load (std::memory_order_acquire);
    result.captureSamples = diagnosticCaptureSamples.load (std::memory_order_acquire);
    result.captureTotalSamples = diagnosticCaptureTotal.load (std::memory_order_acquire);
    result.playbackSamples = diagnosticPlaybackSamples.load (std::memory_order_acquire);
    result.action = getMeasurementActionType();
    return true;
}

juce::String MeasurementAudioEngine::getInputDiagnosticCompletionText() const
{
    const auto reason = (CompletionReason) diagnosticCompletionReason.load (std::memory_order_acquire);
    if (reason == CompletionReason::none)
        return "No capture completion recorded for the current action.";
    if (reason == CompletionReason::completed)
        return "Capture recording completed; see page status for sweep detection / analysis outcome.";
    return completionErrorForReason (reason);
}

void MeasurementAudioEngine::setLiveMonitorInputChannels (
    std::array<int, 2> inputChannels) noexcept
{
    liveMonitorInputChannel0.store (inputChannels[0], std::memory_order_release);
    liveMonitorInputChannel1.store (inputChannels[1], std::memory_order_release);
}

std::uint32_t MeasurementAudioEngine::setLiveMonitorInputChannelsAndGetClipBaseline (
    std::array<int, 2> inputChannels, int logicalChannel) noexcept
{
    // Snapshot first. Any old- or new-route clip racing with publication then
    // changes the generation and conservatively rejects the calibration.
    const auto baseline = getLiveMonitorClipGeneration (logicalChannel);
    setLiveMonitorInputChannels (inputChannels);
    return baseline;
}

std::uint32_t MeasurementAudioEngine::getLiveMonitorClipGeneration (
    int logicalChannel) const noexcept
{
    if (! juce::isPositiveAndBelow (logicalChannel, 2))
        return 0;

    return liveMonitorClipGenerations[(size_t) logicalChannel].load (
        std::memory_order_acquire);
}

void MeasurementAudioEngine::fillResultDiagnosticsFromState (MeasurementCaptureResult& result,
                                                             const MeasurementState& state)
{
    result.outputProtectionTriggered = state.outputProtectionTriggered;
    result.responseCalibrationIdentity=state.responseCalibrationIdentity;
    result.excitationPurpose=state.purpose;
    result.capturedSamples = state.writePosition;
    result.armedDiscardedSamples = state.armedDiscardedSamples;
    result.armedPeakAbs = state.armedPeakAbs;
    result.armedNonFiniteInputSamples = state.armedNonFiniteInputSamples;
    result.peakAbs = state.livePeakAbs;
    result.clipLatched = state.clipLatched;
    result.nonFiniteInputSamples = state.nonFiniteInputSamples;
    result.segments.reserve (state.captureSegments.size());
    for (const auto& segment : state.captureSegments)
        result.segments.push_back ({ segment.outputChannel,
                                     segment.startSample,
                                     (int) segment.signal.size(), segment.gainLinear*state.playbackGainLinear });

    for (int channel = 0; channel < 2; ++channel)
    {
        const auto count = state.inputSampleCounts[(size_t) channel];
        result.rmsLinear[(size_t) channel] = count > 0
            ? std::sqrt (state.inputSumSquares[(size_t) channel] / (double) count)
            : 0.0;
    }
}

void MeasurementAudioEngine::deactivateStatePreservingAudioThreadBuffers (MeasurementState& state) noexcept
{
    state.active = false;
    state.actionType = MeasurementActionType::none;
    state.signalRoute = MeasurementSignalRoute::deviceOutput;
    state.outputChannel = 0;
    state.inputChannels = { 0, -1 };
    state.inputChannelCount = 1;
    state.capturePlaybackCursor = {};
    state.writePosition = 0;
    state.playbackPosition = 0;
    state.levelCheckPhases = {};
    state.totalSamples = 0;
    state.armSilenceSamplesRemaining = 0;
    state.armedDiscardedSamples = 0;
    state.playbackGainLinear = 1.0f;
    state.sampleRate = 0.0;
    state.armedPeakAbs = { 0.0f, 0.0f };
    state.armedNonFiniteInputSamples = { 0, 0 };
    state.livePeakAbs = { 0.0f, 0.0f };
    state.clipLatched = { false, false };
    state.inputSumSquares = { 0.0, 0.0 };
    state.inputSampleCounts = { 0, 0 };
    state.nonFiniteInputSamples = { 0, 0 };
    state.callback = {};
    state.completionReason = CompletionReason::none;
    state.completionPending = false;
}

juce::String MeasurementAudioEngine::completionErrorForReason (CompletionReason reason)
{
    switch (reason)
    {
        case CompletionReason::none:
        case CompletionReason::completed:
            return {};
        case CompletionReason::outputUnavailable:
            return juce::String::fromUTF8 ("측정 중 출력을 사용할 수 없게 됐습니다. 장치 연결을 확인하세요.");
        case CompletionReason::inputUnavailable:
            return juce::String::fromUTF8 ("측정 중 마이크 입력을 사용할 수 없게 됐습니다. 장치 연결을 확인하세요.");
        case CompletionReason::deviceRestarted:
            return juce::String::fromUTF8 ("측정 중 오디오 장치가 다시 시작됐습니다. 다시 측정하세요.");
        case CompletionReason::deviceStopped:
            return juce::String::fromUTF8 ("측정 중 오디오 장치가 멈췄습니다. 연결을 확인하고 다시 측정하세요.");
        case CompletionReason::unsupportedSampleRate:
            return juce::String::fromUTF8 ("측정은 48 kHz에서만 됩니다. 오디오 장치의 샘플레이트를 48000 Hz로 바꾸세요.");
        case CompletionReason::cancelled:
            return "Measurement action cancelled by the control/UI path.";
    }

    return juce::String::fromUTF8 ("측정이 예기치 않게 끝났습니다. 다시 측정하세요.");
}

void MeasurementAudioEngine::finishMeasurementFromAudioThread (CompletionReason reason) noexcept
{
    if (! measurementState.active || measurementState.completionPending)
        return;

    measurementState.active = false;
    measurementState.actionType = MeasurementActionType::none;
    measurementState.completionReason = reason;
    diagnosticCompletionReason.store ((int) reason, std::memory_order_release);
    diagnosticCaptureSamples.store (measurementState.writePosition, std::memory_order_release);
    diagnosticPlaybackSamples.store (measurementState.playbackPosition, std::memory_order_release);
    measurementState.completionPending = true;
    measurementActive.store (false, std::memory_order_release);
    activeActionType.store ((int) MeasurementActionType::none, std::memory_order_release);
    activeSignalRoute.store ((int) MeasurementSignalRoute::deviceOutput, std::memory_order_release);
}

void MeasurementAudioEngine::dispatchPendingMeasurementCompletion()
{
    MeasurementCompletionCallback callback;
    MeasurementCaptureResult result;

    {
        // Completion owns vectors and callbacks, so transfer them on the message
        // thread while callbacks are paused instead of moving/destructing them in
        // the realtime capture path.
        const juce::ScopedLock lock (getDeviceManager().getAudioCallbackLock());
        if (! measurementState.completionPending)
            return;

        result.sampleRate = measurementState.sampleRate;
        result.outputChannel = measurementState.outputChannel;
        result.inputChannels = measurementState.inputChannels;
        result.measurementMicrophoneId = measurementState.measurementMicrophoneId;
        result.independentMicrophoneClock = measurementState.separateClocks;
        result.measurementMicrophoneName = measurementState.measurementMicrophoneName;
        result.inputChannelCount = measurementState.inputChannelCount;
        fillResultDiagnosticsFromState (result, measurementState);

        if (measurementState.completionReason == CompletionReason::completed)
            result.recordedInputs = std::move (measurementState.recordedInputs);
        else
            result.error = completionErrorForReason (measurementState.completionReason);

        callback = std::move (measurementState.callback);
        deactivateStatePreservingAudioThreadBuffers (measurementState);
        measurementSessionBusy.store (false, std::memory_order_release);
    }

    if (callback)
        callback (std::move (result));
}

void MeasurementAudioEngine::audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                                               int numInputChannels,
                                                               float* const* outputChannelData,
                                                               int numOutputChannels,
                                                               int numSamples,
                                                               const juce::AudioIODeviceCallbackContext&)
{
    deviceRecovery.audioCallback();
    if (! deviceRecovery.isAudioAllowed())
    {
        if (outputChannelData != nullptr)
            for (int channel = 0; channel < numOutputChannels; ++channel)
                if (outputChannelData[channel] != nullptr)
                    juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);
        return;
    }
    observeHardwareInput (inputChannelData, numInputChannels, numSamples);
    // JUCE packs active ASIO outputs, while standalone measurement selections
    // use physical device indices. Prepare this bounded view without querying
    // the device or changing the processor's logical-output entry point.
    std::array<float*, maxAudioDeviceOutputChannels> physicalOutputs {};
    if (outputChannelMappingPrepared)
    {
        // Unexpected extra slots have no physical identity in this lifecycle.
        if (outputChannelData != nullptr)
            for (int slot = preparedOutputChannelCount; slot < numOutputChannels; ++slot)
                if (outputChannelData[slot] != nullptr)
                    juce::FloatVectorOperations::clear (outputChannelData[slot], numSamples);
        int physicalWidth = 0;
        for (int slot = 0; slot < preparedOutputChannelCount; ++slot)
        {
            const auto physical = callbackOutputPhysicalChannels[(size_t) slot];
            if (outputChannelData != nullptr && slot < numOutputChannels)
                physicalOutputs[(size_t) physical] = outputChannelData[slot];
            physicalWidth = juce::jmax (physicalWidth, physical + 1);
        }
        outputChannelData = physicalOutputs.data();
        numOutputChannels = physicalWidth;
    }
    processMeasurementAudioBlock (inputChannelData,
                                  numInputChannels,
                                  outputChannelData,
                                  numOutputChannels,
                                  numSamples);
}

void MeasurementAudioEngine::processExternalAudioBlock (const float* const* inputChannelData,
                                                         int numInputChannels,
                                                         float* const* destinationChannelData,
                                                         int numDestinationChannels,
                                                         int numSamples,
                                                         float* const* rawReferenceChannelData)
{
    processMeasurementAudioBlock (inputChannelData,
                                  numInputChannels,
                                  destinationChannelData,
                                  numDestinationChannels,
                                  numSamples,
                                  rawReferenceChannelData);
}

const std::uint8_t* MeasurementAudioEngine::getCorrectedCaptureRawReferenceMask() const noexcept
{
    return measurementState.rawReferenceMask.data();
}

int MeasurementAudioEngine::getCorrectedCaptureRawReferenceMaskSize() const noexcept
{
    return measurementState.rawReferenceMaskSize;
}

void MeasurementAudioEngine::noteCorrectedVerificationOutputDiagnostics (int protectedSamples, int nonFiniteSamples) noexcept
{
    if (measurementState.signalRoute == MeasurementSignalRoute::processorCorrectedOutput
        && (measurementState.active || measurementState.completionPending))
        measurementState.outputProtectionTriggered |= protectedSamples > 0 || nonFiniteSamples > 0;
}

void MeasurementAudioEngine::notePhysicalMeasurementOutputDiagnostics(int protectedSamples,int nonFiniteSamples) noexcept
{
    if(measurementState.active||measurementState.completionPending)
        measurementState.outputProtectionTriggered|=protectedSamples>0||nonFiniteSamples>0;
}

void MeasurementAudioEngine::processMeasurementAudioBlock (const float* const* inputChannelData,
                                                            int numInputChannels,
                                                            float* const* outputChannelData,
                                                            int numOutputChannels,
                                                            int numSamples,
                                                            float* const* rawReferenceChannelData)
{
    juce::ScopedNoDenormals noDenormals;
    measurementState.rawReferenceMaskSize = 0;
    const auto correctedCapture = measurementState.signalRoute == MeasurementSignalRoute::processorCorrectedOutput;
    if (rawReferenceChannelData != nullptr)
        for (int channel = 0; channel < numOutputChannels; ++channel)
            if (rawReferenceChannelData[channel] != nullptr)
                juce::FloatVectorOperations::clear (rawReferenceChannelData[channel], numSamples);
    if (correctedCapture)
    {
        if (rawReferenceChannelData == nullptr || numSamples > (int) measurementState.rawReferenceMask.size())
        {
            if (outputChannelData != nullptr)
                for (int channel = 0; channel < numOutputChannels; ++channel)
                    if (outputChannelData[channel] != nullptr)
                        juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);
            finishMeasurementFromAudioThread (CompletionReason::outputUnavailable);
            return;
        }
        std::fill_n (measurementState.rawReferenceMask.begin(), numSamples, (std::uint8_t) 0);
        measurementState.rawReferenceMaskSize = numSamples;
    }
    if (! requiredSampleRateActive.load (std::memory_order_acquire))
    {
        if (outputChannelData != nullptr)
            for (int channel = 0; channel < numOutputChannels; ++channel)
                if (outputChannelData[channel] != nullptr)
                    juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);
        return;
    }
    measurementBlockCount.fetch_add (1, std::memory_order_release);
    // Expand the packed active channels into a bounded physical-index view.
    // Keep physical indices in measurement metadata and all existing validation.
    // The pointer view lives on the stack; no device queries or allocation here.
    std::array<const float*, maxAudioDeviceInputChannels> physicalInputs {};
    if (independentMicrophoneSelected)
    {
        const auto valid = microphoneBlockValid && microphoneBlockSamples == numSamples
            && microphoneBlockSerial == hardwareCallbackCount.load (std::memory_order_relaxed);
        inputChannelData = valid ? microphoneBlock.getArrayOfReadPointers() : nullptr;
        numInputChannels = valid ? microphoneBlockChannels : 0;
        if (measurementState.active && (measurementMicrophone == nullptr
            || measurementState.microphoneDiscontinuityBaseline != measurementMicrophone->measurementDiscontinuityCount()))
        {
            inputChannelData = nullptr;
            numInputChannels = 0;
        }
    }
    else if (inputChannelMappingPrepared)
    {
        int physicalWidth = 0;
        for (int slot = 0; slot < preparedInputChannelCount; ++slot)
        {
            const auto physical = callbackInputPhysicalChannels[(size_t) slot];
            if (inputChannelData != nullptr && slot < numInputChannels)
                physicalInputs[(size_t) physical] = inputChannelData[slot];
            physicalWidth = juce::jmax (physicalWidth, physical + 1);
        }
        inputChannelData = physicalInputs.data();
        numInputChannels = physicalWidth;
    }

    if (outputChannelData != nullptr)
        for (int channel = 0; channel < numOutputChannels; ++channel)
            if (outputChannelData[channel] != nullptr)
                juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);

    if (! measurementActive.load (std::memory_order_acquire) || ! measurementState.active)
    {
        // Capture completion must not freeze the live meter while a worker
        // analyses the recorded data. Publish the last selected microphone
        // channels from preallocated storage without changing capture state.
        const std::array<int, 2> monitorInputs {
            liveMonitorInputChannel0.load (std::memory_order_acquire),
            liveMonitorInputChannel1.load (std::memory_order_acquire)
        };
        for (int logicalChannel = 0; logicalChannel < 2; ++logicalChannel)
        {
            const auto physicalChannel = monitorInputs[(size_t) logicalChannel];
            const auto inputAvailable = inputChannelData != nullptr
                && physicalChannel >= 0 && physicalChannel < numInputChannels
                && inputChannelData[physicalChannel] != nullptr;
            if (! inputAvailable)
                continue;

            auto blockClipped = false;
            for (int sample = 0; sample < numSamples; ++sample)
            {
                const auto value = inputChannelData[physicalChannel][sample];
                if (std::isfinite (value)
                    && std::abs (value) >= nearFullScaleWarningThreshold)
                {
                    blockClipped = true;
                    break;
                }
            }
            if (blockClipped)
                liveMonitorClipGenerations[(size_t) logicalChannel].fetch_add (
                    1, std::memory_order_release);
        }

        const juce::SpinLock::ScopedTryLockType previewPublicationLock (previewLock);
        if (previewPublicationLock.isLocked())
        {
            const auto previewCapacity = juce::jmin (
                (int) latestInputPreview.blocks[0].size(),
                (int) latestInputPreview.blocks[1].size());
            const auto previewSamples = juce::jlimit (0, previewCapacity, numSamples);
            auto anyInputAvailable = false;
            std::array<float, 2> blockPeaks {};
            std::array<bool, 2> blockClips {};

            for (int logicalChannel = 0; logicalChannel < 2; ++logicalChannel)
            {
                auto& destination = latestInputPreview.blocks[(size_t) logicalChannel];
                const auto physicalChannel = monitorInputs[(size_t) logicalChannel];
                const auto inputAvailable = inputChannelData != nullptr
                    && physicalChannel >= 0 && physicalChannel < numInputChannels
                    && inputChannelData[physicalChannel] != nullptr;
                anyInputAvailable = anyInputAvailable || inputAvailable;

                for (int sample = 0; sample < previewSamples; ++sample)
                {
                    auto value = inputAvailable ? inputChannelData[physicalChannel][sample] : 0.0f;
                    if (! std::isfinite (value))
                        value = 0.0f;
                    destination[(size_t) sample] = value;
                    blockPeaks[(size_t) logicalChannel] =
                        juce::jmax (blockPeaks[(size_t) logicalChannel], std::abs (value));
                }
                blockClips[(size_t) logicalChannel] =
                    blockPeaks[(size_t) logicalChannel] >= nearFullScaleWarningThreshold;
            }

            latestInputPreview.sampleCount = anyInputAvailable ? previewSamples : 0;
            latestInputPreview.actionType = MeasurementActionType::none;
            latestInputPreview.peakAbs = blockPeaks;
            latestInputPreview.clipLatched = blockClips;
            previewCount.fetch_add (1, std::memory_order_release);
        }
        return;
    }

    // The UI may skip one preview update, but measurement playback/capture must
    // never wait for a preview copy. This lock is therefore try-only here.
    const juce::SpinLock::ScopedTryLockType previewPublicationLock (previewLock);
    const auto publishPreview = previewPublicationLock.isLocked();
    auto previewSamples = 0;
    if (publishPreview)
    {
        const auto previewCapacity = juce::jmin ((int) latestInputPreview.blocks[0].size(),
                                                 (int) latestInputPreview.blocks[1].size());
        previewSamples = juce::jlimit (0, previewCapacity, numSamples);
        latestInputPreview.sampleCount = previewSamples;
        for (auto& block : latestInputPreview.blocks)
            std::fill_n (block.begin(), (size_t) previewSamples, 0.0f);
    }

    if (!measurementState.recordOnly && ! hasOutputForAction (outputChannelData,
                               numOutputChannels,
                               measurementState.actionType,
                               measurementState.outputChannel,
                               measurementState.levelCheckOutputChannels,
                               measurementState.levelCheckOutputChannelCount,
                               measurementState.captureSegments))
    {
        finishMeasurementFromAudioThread (CompletionReason::outputUnavailable);
        return;
    }

    if (! hasCaptureInputs (inputChannelData,
                            numInputChannels,
                            measurementState.inputChannels,
                            measurementState.inputChannelCount))
    {
        finishMeasurementFromAudioThread (CompletionReason::inputUnavailable);
        return;
    }

    const auto consumeInputSample = [&] (int logicalInput, int sample, bool includeInCaptureDiagnostics, bool writeCaptureSample)
    {
        const auto physicalInput = measurementState.inputChannels[(size_t) logicalInput];
        auto value = inputChannelData[physicalInput][sample];
        if (! std::isfinite (value))
        {
            value = 0.0f;
            if (includeInCaptureDiagnostics)
            {
                auto& count = measurementState.nonFiniteInputSamples[(size_t) logicalInput];
                if (count < std::numeric_limits<int>::max())
                    ++count;
            }
            else if (measurementState.actionType == MeasurementActionType::capture)
                ++measurementState.armedNonFiniteInputSamples[(size_t) logicalInput];
        }

        if (publishPreview && sample < previewSamples)
            latestInputPreview.blocks[(size_t) logicalInput][(size_t) sample] = value;
        const auto absValue = std::abs (value);

        if (! includeInCaptureDiagnostics)
        {
            if (measurementState.actionType == MeasurementActionType::capture)
                measurementState.armedPeakAbs[(size_t) logicalInput] = juce::jmax (measurementState.armedPeakAbs[(size_t) logicalInput], absValue);
            return;
        }

        measurementState.livePeakAbs[(size_t) logicalInput] = juce::jmax (measurementState.livePeakAbs[(size_t) logicalInput], absValue);
        measurementState.inputSumSquares[(size_t) logicalInput] += (double) value * (double) value;
        ++measurementState.inputSampleCounts[(size_t) logicalInput];

        if (absValue >= nearFullScaleWarningThreshold)
            measurementState.clipLatched[(size_t) logicalInput] = true;

        if (writeCaptureSample)
            measurementState.recordedInputs[(size_t) logicalInput][(size_t) measurementState.writePosition] = value;
    };

    for (int sample = 0; sample < numSamples; ++sample)
    {
        if (measurementState.actionType == MeasurementActionType::capture
            && measurementState.writePosition >= measurementState.totalSamples)
            break;

        if (measurementState.actionType == MeasurementActionType::capture
            && measurementState.armSilenceSamplesRemaining > 0)
        {
            for (int inputChannel = 0; inputChannel < measurementState.inputChannelCount; ++inputChannel)
                consumeInputSample (inputChannel, sample, false, false);

            --measurementState.armSilenceSamplesRemaining;
            ++measurementState.armedDiscardedSamples;
            continue;
        }

        if (measurementState.actionType == MeasurementActionType::levelCheck)
        {
            for (int index = 0; index < measurementState.levelCheckOutputChannelCount; ++index)
            {
                const auto channel = measurementState.levelCheckOutputChannels[(size_t) index];
                if (channel < 0 || channel >= numOutputChannels || outputChannelData[channel] == nullptr)
                    continue;

                const auto& excitation = measurementState.excitationSignals[(size_t) index];
                if (excitation.empty())
                    continue;

                auto& phase = measurementState.levelCheckPhases[(size_t) index];
                outputChannelData[channel][sample] = excitation[phase] * measurementState.playbackGainLinear;
                if (++phase == excitation.size())
                    phase = 0;
            }
        }
        else
        {
            auto outputChannel = -1;
            auto excitationSample = 0.0f;
            if (readMeasurementCaptureTimelineSample (measurementState.captureSegments,
                                                      measurementState.capturePlaybackCursor,
                                                      measurementState.writePosition,
                                                      outputChannel,
                                                      excitationSample))
            {
                const auto& segment = measurementState.captureSegments[(size_t) measurementState.capturePlaybackCursor.segmentIndex];
                auto* const* destinations = correctedCapture && segment.bypassOutputProcessing
                    ? rawReferenceChannelData : outputChannelData;
                if (correctedCapture && segment.bypassOutputProcessing)
                    measurementState.rawReferenceMask[(size_t) sample] = 1;
                const auto value = excitationSample * measurementState.playbackGainLinear;
                if (segment.outputChannels.empty())
                {
                    if (destinations[outputChannel] != nullptr) destinations[outputChannel][sample] = value;
                }
                else
                    for (size_t index = 0; index < segment.outputChannels.size(); ++index)
                    {
                        const auto channel = segment.outputChannels[index];
                        const auto channelGain = segment.outputChannelGains.empty() ? 1.0f : segment.outputChannelGains[index];
                        if (destinations[channel] != nullptr) destinations[channel][sample] = value * channelGain;
                    }
            }
        }

        for (int inputChannel = 0; inputChannel < measurementState.inputChannelCount; ++inputChannel)
            consumeInputSample (inputChannel,
                                sample,
                                true,
                                measurementState.actionType == MeasurementActionType::capture);

        if (measurementState.actionType == MeasurementActionType::levelCheck)
        {
            if (measurementState.playbackPosition < std::numeric_limits<int>::max())
                ++measurementState.playbackPosition;
        }
        else
            ++measurementState.writePosition;
    }

    if (publishPreview)
    {
        latestInputPreview.sampleRate = measurementState.sampleRate;
        latestInputPreview.actionType = measurementState.actionType;
        latestInputPreview.peakAbs = measurementState.livePeakAbs;
        latestInputPreview.clipLatched = measurementState.clipLatched;
        previewCount.fetch_add (1, std::memory_order_release);
    }

    diagnosticCaptureSamples.store (measurementState.writePosition, std::memory_order_release);
    diagnosticPlaybackSamples.store (measurementState.playbackPosition, std::memory_order_release);
    if (measurementState.actionType == MeasurementActionType::capture
        && measurementState.writePosition >= measurementState.totalSamples)
        finishMeasurementFromAudioThread (CompletionReason::completed);
}

void MeasurementAudioEngine::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    if (ownsAudioCallback) deviceRecovery.deviceStarting();
    audioDeviceLifecycleGeneration.fetch_add (1, std::memory_order_acq_rel);
    if (device == nullptr)
        return;
    if (independentMicrophoneSelected)
    {
        microphoneBlockValid = false;
        microphoneReopenPending.store (true, std::memory_order_release);
        triggerAsyncUpdate();
    }

    const auto sampleRateIsRequired = isRequiredMeasurementSampleRate (device->getCurrentSampleRate());
    const auto correctionWasAwaitingDeviceStart = requiredStandaloneSampleRateCorrectionAwaitingDeviceStart.exchange (false, std::memory_order_acq_rel);
    const auto correctionOwnsThisStart = requiredStandaloneSampleRateCorrectionInProgress.load (std::memory_order_acquire)
        || correctionWasAwaitingDeviceStart;
    if (ownsAudioCallback && ! correctionOwnsThisStart)
        requiredStandaloneSampleRateCorrectionAttempted.store (false, std::memory_order_release);
    requiredSampleRateActive.store (sampleRateIsRequired, std::memory_order_release);
    if (! sampleRateIsRequired)
    {
        diagnosticCompletionReason.store ((int) CompletionReason::unsupportedSampleRate, std::memory_order_release);
        if (ownsAudioCallback)
            requestRequiredStandaloneSampleRate();
    }
    diagnosticDeviceRunning.store (true, std::memory_order_release);
    const auto activeInputs = device->getActiveInputChannels();
    preparedInputChannelCount = 0;
    for (int physical = 0; physical < maxAudioDeviceInputChannels; ++physical)
        if (activeInputs[physical])
            callbackInputPhysicalChannels[(size_t) preparedInputChannelCount++] = physical;
    inputChannelMappingPrepared = true;
    const auto activeOutputs = device->getActiveOutputChannels();
    preparedOutputChannelCount = 0;
    for (int physical = 0; physical < maxAudioDeviceOutputChannels; ++physical)
        if (activeOutputs[physical])
            callbackOutputPhysicalChannels[(size_t) preparedOutputChannelCount++] = physical;
    outputChannelMappingPrepared = true;
    if (measurementState.active && measurementState.actionType == MeasurementActionType::capture)
    {
        finishMeasurementFromAudioThread (CompletionReason::deviceRestarted);
    }
    else if (measurementState.active)
    {
        diagnosticCompletionReason.store ((int) CompletionReason::deviceRestarted, std::memory_order_release);
        deactivateStatePreservingAudioThreadBuffers (measurementState);
        measurementActive.store (false, std::memory_order_release);
        measurementSessionBusy.store (false, std::memory_order_release);
        activeActionType.store ((int) MeasurementActionType::none, std::memory_order_release);
        activeSignalRoute.store ((int) MeasurementSignalRoute::deviceOutput, std::memory_order_release);
    }

    {
        const juce::SpinLock::ScopedLockType lock (previewLock);
        const auto blockSamples = latestInputBlockCapacityForDevice (*device);
        latestInputPreview.blocks[0].assign (blockSamples, 0.0f);
        latestInputPreview.blocks[1].assign (blockSamples, 0.0f);
        latestInputPreview.sampleCount = 0;
        latestInputPreview.sampleRate = sampleRateIsRequired ? device->getCurrentSampleRate() : 0.0;
        latestInputPreview.actionType = MeasurementActionType::none;
        latestInputPreview.peakAbs = { 0.0f, 0.0f };
        latestInputPreview.clipLatched = { false, false };
    }
}

void MeasurementAudioEngine::requestRequiredStandaloneSampleRate()
{
    if (! requiredStandaloneSampleRateCorrectionAttempted.exchange (true, std::memory_order_acq_rel)
        && ! requiredStandaloneSampleRateCorrectionPending.exchange (true, std::memory_order_acq_rel))
        triggerAsyncUpdate();
}

void MeasurementAudioEngine::handleAsyncUpdate()
{
    serviceMeasurementMicrophone();
    requiredStandaloneSampleRateCorrectionPending.store (false, std::memory_order_release);
    if (! ownsAudioCallback)
        return;

    auto* device = deviceManager.getCurrentAudioDevice();
    if (device != nullptr && isRequiredMeasurementSampleRate (device->getCurrentSampleRate()))
    {
        requiredSampleRateActive.store (true, std::memory_order_release);
        requiredStandaloneSampleRateCorrectionAttempted.store (false, std::memory_order_release);
        return;
    }

    requiredStandaloneSampleRateCorrectionInProgress.store (true, std::memory_order_release);
    requiredStandaloneSampleRateCorrectionAwaitingDeviceStart.store (true, std::memory_order_release);
    juce::String error;
    const auto applied = applyRequiredMeasurementSampleRate (deviceManager, error);
    requiredStandaloneSampleRateCorrectionInProgress.store (false, std::memory_order_release);
    if (! applied)
        requiredStandaloneSampleRateCorrectionAwaitingDeviceStart.store (false, std::memory_order_release);
    if (! applied)
    {
        requiredSampleRateActive.store (false, std::memory_order_release);
        diagnosticCompletionReason.store ((int) CompletionReason::unsupportedSampleRate, std::memory_order_release);
    }
}

void MeasurementAudioEngine::audioDeviceStopped()
{
    if (ownsAudioCallback) deviceRecovery.deviceStopped();
    audioDeviceLifecycleGeneration.fetch_add (1, std::memory_order_acq_rel);
    diagnosticDeviceRunning.store (false, std::memory_order_release);
    if (independentMicrophoneSelected)
    {
        microphoneBlockValid = false;
        microphoneReopenPending.store (true, std::memory_order_release);
        triggerAsyncUpdate();
    }
    {
        const juce::SpinLock::ScopedLockType lock (previewLock);
        latestInputPreview.sampleCount = 0;
        latestInputPreview.peakAbs = {};
        latestInputPreview.clipLatched = {};
    }
    // A completed capture still owns its result vectors and callback until the
    // message thread dispatches them. A later stop notification must not erase it.
    if (measurementState.completionPending)
        return;

    if (measurementState.active && measurementState.actionType == MeasurementActionType::capture)
    {
        finishMeasurementFromAudioThread (CompletionReason::deviceStopped);
        return;
    }

    if (measurementState.active)
        diagnosticCompletionReason.store ((int) CompletionReason::deviceStopped, std::memory_order_release);
    deactivateStatePreservingAudioThreadBuffers (measurementState);
    measurementActive.store (false, std::memory_order_release);
    measurementSessionBusy.store (false, std::memory_order_release);
    activeActionType.store ((int) MeasurementActionType::none, std::memory_order_release);
    activeSignalRoute.store ((int) MeasurementSignalRoute::deviceOutput, std::memory_order_release);
}
} // namespace xtc

