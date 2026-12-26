#include "AuxOutputDeviceSink.h"
#include "Audio/VirtualAvr/OutputSafety.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
float sanitiseMirrorSample (float sample) noexcept
{
    return std::isfinite (sample) ? juce::jlimit (-8.0f, 8.0f, sample) : 0.0f;
}

int nextPowerOfTwo (int value) noexcept
{
    auto result = 1;
    while (result < value && result <= (std::numeric_limits<int>::max() / 2))
        result <<= 1;
    return result;
}
}

AuxOutputDeviceSink::AuxOutputDeviceSink()
{
}

AuxOutputDeviceSink::~AuxOutputDeviceSink()
{
    deviceRecovery.stop();
    deviceManager.removeAudioCallback (this);
}

AuxOutputDeviceSink::ScopedRealtimeRingAccess::ScopedRealtimeRingAccess (
    AuxOutputDeviceSink& ownerToUse) noexcept
    : owner (ownerToUse),
      acquired (owner.tryEnterRealtimeRingAccess())
{
}

AuxOutputDeviceSink::ScopedRealtimeRingAccess::~ScopedRealtimeRingAccess()
{
    if (acquired)
        owner.leaveRealtimeRingAccess();
}

AuxOutputDeviceSink::ScopedRingMutation::ScopedRingMutation (
    AuxOutputDeviceSink& ownerToUse) noexcept
    : owner (ownerToUse)
{
    owner.beginRingMutation();
}

AuxOutputDeviceSink::ScopedRingMutation::~ScopedRingMutation()
{
    owner.endRingMutation();
}

bool AuxOutputDeviceSink::initialise (juce::String& error,
                                      const juce::String& savedDeviceStateXml,
                                      bool shouldOpenSavedDevice)
{
    juce::String initialiseError;
    std::unique_ptr<juce::XmlElement> savedState;

    if (! shouldOpenSavedDevice)
    {
        initialiseError = deviceManager.initialise (0, 0, nullptr, false, {}, nullptr);
    }
    else if (savedDeviceStateXml.isNotEmpty())
    {
        savedState = juce::parseXML (savedDeviceStateXml);
        if (savedState != nullptr)
            initialiseError = deviceManager.initialise (0, 256, savedState.get(), false, {}, nullptr);
        else
            initialiseError = "Saved auxiliary output device state could not be parsed.";
    }

    if (shouldOpenSavedDevice && savedDeviceStateXml.isEmpty())
        initialiseError = deviceManager.initialise (0, 256, nullptr, true, {}, nullptr);

    deviceRecovery.start (savedState.get());
    deviceManager.addAudioCallback (this);
    confirmedOutputChannels.store (juce::jmin (maximumAssignedOutputChannels,
        juce::jmax (deviceChannelCount.load(), deviceRecovery.getRequestedOutputChannelCount())));
    if (initialiseError.isNotEmpty())
    {
        error = initialiseError;
        return false;
    }

    return true;
}

bool AuxOutputDeviceSink::serviceDeviceRecovery (double nowMs, bool mayReopen, bool force)
{
    if (! isEnabled() || servicingRecovery || changingTiming.load()) return false;
    const juce::ScopedValueSetter<bool> servicing (servicingRecovery, true);
    const auto changed = deviceRecovery.service (nowMs, mayReopen, force);
    if (! isEnabled())
    {
        deviceManager.closeAudioDevice();
        return false;
    }
    if (changed)
        confirmedOutputChannels.store (deviceChannelCount.load (std::memory_order_acquire), std::memory_order_release);
    if (! deviceRecovery.hasConnectionIntent())
        confirmedOutputChannels.store (0, std::memory_order_release);
    return changed;
}


juce::AudioDeviceManager& AuxOutputDeviceSink::getDeviceManager() noexcept
{
    return deviceManager;
}

const juce::AudioDeviceManager& AuxOutputDeviceSink::getDeviceManager() const noexcept
{
    return deviceManager;
}

juce::String AuxOutputDeviceSink::serialiseDeviceState() const
{
    // The user added this output, so its slot keeps the device it plays on.
    if (auto state = deviceRecovery.createSnapshotXml())
        return state->toString();

    return {};
}

void AuxOutputDeviceSink::setEnabled (bool shouldEnable) noexcept
{
    enabled.store (shouldEnable, std::memory_order_release);
    readNeedsReprime.store (true, std::memory_order_release);
    if (! shouldEnable)
    {
        deviceRecovery.stop();
        // A reentrant removal must not destroy the driver from inside its open().
        if (! changingTiming.load() && ! servicingRecovery)
            deviceManager.closeAudioDevice();
    }
}

bool AuxOutputDeviceSink::isEnabled() const noexcept
{
    return enabled.load (std::memory_order_acquire);
}

int AuxOutputDeviceSink::getAssignedOutputChannelCount() const noexcept
{
    if (! enabled.load (std::memory_order_acquire))
        return 0;

    return juce::jmax (0, deviceRecovery.isMonitoring()
        ? confirmedOutputChannels.load (std::memory_order_acquire)
        : deviceChannelCount.load (std::memory_order_acquire));
}

bool AuxOutputDeviceSink::syncDeviceTiming (double sampleRate, int bufferSize, juce::String& error)
{
    error.clear();
    if (changingTiming.load() || servicingRecovery) return false;

    if (! enabled.load (std::memory_order_acquire)
        || ! std::isfinite (sampleRate)
        || sampleRate <= 0.0
        || deviceManager.getCurrentAudioDevice() == nullptr)
    {
        return true;
    }

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    deviceManager.getAudioDeviceSetup (setup);
    if (! deviceRecovery.matchesRequestedPorts (setup)) return true;
    auto* device = deviceManager.getCurrentAudioDevice();
    const auto asio = deviceManager.getCurrentAudioDeviceType().equalsIgnoreCase ("ASIO");
    // Independent ASIO drivers need not support the primary driver's block.
    // Follow the actual negotiated block, including control-panel restarts;
    // the output transport already aligns unlike device blocks and latencies.
    const auto currentBufferSize = asio ? device->getCurrentBufferSizeSamples() : setup.bufferSize;
    const auto currentSampleRate = asio ? device->getCurrentSampleRate() : setup.sampleRate;
    const auto safeBufferSize = asio ? currentBufferSize : (bufferSize > 0 ? bufferSize : setup.bufferSize);
    if (std::abs (currentSampleRate - sampleRate) < 1.0 && currentBufferSize == safeBufferSize)
        return true;

    setup.sampleRate = sampleRate;
    setup.bufferSize = safeBufferSize;
    // Reopen the resolved ports, not a fresh default channel selection.
    setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
    changingTiming.store(true);
    error = deviceManager.setAudioDeviceSetup (setup, false);
    if (! isEnabled())
    {
        deviceManager.closeAudioDevice();
        changingTiming.store(false);
        return false;
    }
    if (error.isEmpty() && asio)
    {
        auto* openedDevice = deviceManager.getCurrentAudioDevice();
        const auto actualRate = openedDevice != nullptr ? openedDevice->getCurrentSampleRate() : 0.0;
        if (! std::isfinite (actualRate) || std::abs (actualRate - sampleRate) >= 1.0)
            error = "Additional ASIO output did not open at the required sample rate: "
                  + juce::String (sampleRate, 0) + " Hz.";
    }
    if (error.isEmpty() && ! deviceRecovery.acceptReopenedTiming (setup))
        error = juce::String::fromUTF8 ("추가 출력 장치를 다시 연 뒤 사용 가능한 채널이 바뀌었습니다.");
    if (error.isNotEmpty()) deviceRecovery.deviceStopped();
    changingTiming.store(false);
    return error.isEmpty();
}

void AuxOutputDeviceSink::prepareForPrimaryDevice (double sampleRate, int /*maximumBlockSize*/, int channelCount)
{
    primarySampleRate.store (std::isfinite (sampleRate) && sampleRate > 0.0 ? sampleRate : 0.0, std::memory_order_release);
    primaryChannelCount.store (juce::jmax (0, channelCount), std::memory_order_release);

    // This sink owns a separate device callback. Its ring can be resized when the
    // primary routing layout changes, so pause the aux callback before changing
    // vector storage or resetting the producer/consumer timeline.
    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    const juce::SpinLock::ScopedLockType ringLock (ringAccessLock);
    const ScopedRingMutation mutation (*this);
    ensureRingCapacity (juce::jmax (1, channelCount), sampleRate);
    resetRing();
}

void AuxOutputDeviceSink::reset()
{
    // The primary callback may already be stopped while this aux device still
    // renders. Serialise with that independent callback before touching the
    // non-atomic read position and shared ring timeline.
    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    const juce::SpinLock::ScopedLockType ringLock (ringAccessLock);
    const ScopedRingMutation mutation (*this);
    resetRing();
}

void AuxOutputDeviceSink::pushFromOutputSlice (const juce::AudioBuffer<float>& sourceBuffer,
                                               int sourceChannelOffset,
                                               int numOutputChannels,
                                               int numSamples, double primaryCallbackMs, bool newSourceEpoch) noexcept
{
    if (changingTiming.load() || ! deviceRecovery.isAudioAllowed()
        || virtualAvrEndpoint.load(std::memory_order_acquire)
        || ! enabled.load (std::memory_order_acquire)
        || ! running.load (std::memory_order_acquire)
        || appliedTimingRevision.load() != timingRevision.load()
        || sourceChannelOffset < 0
        || numOutputChannels <= 0
        || numSamples <= 0
        || sourceChannelOffset >= sourceBuffer.getNumChannels())
    {
        return;
    }

    const ScopedRealtimeRingAccess ringAccess (*this);
    if (! ringAccess.isAcquired() || changingTiming.load() || appliedTimingRevision.load()!=timingRevision.load()
        || ringCapacityFrames <= 0 || ! ratesMatch())
        return;

    latestSourceChannelOffset.store (sourceChannelOffset, std::memory_order_release);
    latestSourceChannelCount.store (numOutputChannels, std::memory_order_release);

    const auto writeIndex = writeFrameIndex.load (std::memory_order_acquire);
    const auto readPosition = readFramePositionForWriter.load (std::memory_order_acquire);
    const auto queuedFrames = (double) writeIndex - readPosition;
    if (queuedFrames > (double) ringCapacityFrames - (double) numSamples - 4.0)
    {
        overrunFrameCount.fetch_add ((std::uint64_t) numSamples, std::memory_order_acq_rel);
        readNeedsReprime.store (true, std::memory_order_release);
        producerDroppedBlock = true;
        return;
    }

    if (newSourceEpoch || producerDroppedBlock)
        producerEpochFloor = (double) writeIndex;
    producerDroppedBlock = false;
    const auto availableSourceChannels = juce::jmax (0, sourceBuffer.getNumChannels() - sourceChannelOffset);
    const auto channelsToCopy = juce::jmin (juce::jmin (numOutputChannels, availableSourceChannels), (int) ring.size());

    for (int sample = 0; sample < numSamples; ++sample)
    {
        const auto slot = (size_t) ((writeIndex + (std::uint64_t) sample) & ringMask);

        for (int channel = 0; channel < channelsToCopy; ++channel)
            ring[(size_t) channel][slot] = sanitiseMirrorSample (sourceBuffer.getSample (sourceChannelOffset + channel, sample));

        for (int channel = channelsToCopy; channel < (int) ring.size(); ++channel)
            ring[(size_t) channel][slot] = 0.0f;
    }

    writeFrameIndex.store (writeIndex + (std::uint64_t) numSamples, std::memory_order_release);
    pushedFrameCount.fetch_add ((std::uint64_t) numSamples, std::memory_order_acq_rel);
    // A bounded atomic snapshot, published only after its ring data is committed.
    anchorSequence.fetch_add (1, std::memory_order_seq_cst);
    anchorFrame.store ((double) writeIndex, std::memory_order_seq_cst);
    anchorCallbackMs.store (primaryCallbackMs, std::memory_order_seq_cst);
    anchorEpochFloor.store (producerEpochFloor, std::memory_order_seq_cst);
    anchorSequence.fetch_add (1, std::memory_order_seq_cst);
}

AuxOutputDeviceDiagnostics AuxOutputDeviceSink::getDiagnostics() const
{
    AuxOutputDeviceDiagnostics diagnostics;
    diagnostics.enabled = enabled.load (std::memory_order_acquire);
    diagnostics.running = running.load (std::memory_order_acquire);
    diagnostics.primarySampleRate = primarySampleRate.load (std::memory_order_acquire);
    diagnostics.deviceSampleRate = deviceSampleRate.load (std::memory_order_acquire);
    diagnostics.sampleRateMismatch = diagnostics.enabled
                                  && diagnostics.running
                                  && diagnostics.primarySampleRate > 0.0
                                  && diagnostics.deviceSampleRate > 0.0
                                  && std::abs (diagnostics.primarySampleRate - diagnostics.deviceSampleRate) >= 1.0;
    diagnostics.primaryChannels = primaryChannelCount.load (std::memory_order_acquire);
    diagnostics.deviceChannels = deviceChannelCount.load (std::memory_order_acquire);
    diagnostics.sourceChannelOffset = latestSourceChannelOffset.load (std::memory_order_acquire);
    diagnostics.sourceChannels = latestSourceChannelCount.load (std::memory_order_acquire);
    diagnostics.bufferFillMs = latestBufferFillMs.load (std::memory_order_acquire);
    diagnostics.readRatio = latestReadRatio.load (std::memory_order_acquire);
    diagnostics.transportTimingReady = appliedTimingRevision.load() == timingRevision.load()
        && commonPresentationFrames.load() > 0;
    diagnostics.deviceBlockSize = deviceBlockSize.load();
    diagnostics.deviceLatencySamples = deviceLatencySamples.load();
    diagnostics.commonPresentationMs = diagnostics.primarySampleRate > 0
        ? 1000.0 * commonPresentationFrames.load() / diagnostics.primarySampleRate : 0.0;
    diagnostics.alignmentErrorMs = latestAlignmentErrorMs.load();
    diagnostics.pushedFrames = pushedFrameCount.load (std::memory_order_acquire);
    diagnostics.underrunFrames = underrunFrameCount.load (std::memory_order_acquire);
    diagnostics.overrunFrames = overrunFrameCount.load (std::memory_order_acquire);
    diagnostics.resyncCount = resyncCounter.load (std::memory_order_acquire);

    if (auto* device = deviceManager.getCurrentAudioDevice())
        diagnostics.deviceName = device->getName();

    return diagnostics;
}

void AuxOutputDeviceSink::audioDeviceIOCallbackWithContext (const float* const*,
                                                            int,
                                                            float* const* outputChannelData,
                                                            int numOutputChannels,
                                                            int numSamples,
                                                            const juce::AudioIODeviceCallbackContext&)
{
    const auto callbackMs = juce::Time::getMillisecondCounterHiRes();
    juce::ScopedNoDenormals noDenormals;
    deviceRecovery.audioCallback();

    if (outputChannelData != nullptr)
    {
        for (int channel = 0; channel < numOutputChannels; ++channel)
            if (outputChannelData[channel] != nullptr)
                juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);
    }

    if (changingTiming.load() || ! deviceRecovery.isAudioAllowed()
        || ! enabled.load (std::memory_order_acquire)
        || ! running.load (std::memory_order_acquire)
        || outputChannelData == nullptr
        || numOutputChannels <= 0
        || numSamples <= 0)
    {
        return;
    }

    const ScopedRealtimeRingAccess ringAccess (*this);
    if (! ringAccess.isAcquired() || ringCapacityFrames <= 0 || ! ratesMatch())
        return;

    renderAtTime (outputChannelData, numOutputChannels, numSamples, callbackMs);
}

void AuxOutputDeviceSink::renderAtTime (float* const* outputs, int channels, int samples, double callbackMs) noexcept
{
    const double rate = deviceSampleRate.load();
    const int presentation = commonPresentationFrames.load();
    if (rate <= 0 || presentation <= 0 || appliedTimingRevision.load() != timingRevision.load()) return;
    // Publication contention is not missing audio. Bounded attempts, then retain
    // the last coherent anchor; extrapolation and committed-data guards still apply.
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        const auto sequence = anchorSequence.load (std::memory_order_seq_cst);
        if (sequence == 0 || (sequence & 1U) != 0) continue;
        const auto frame = anchorFrame.load (std::memory_order_seq_cst);
        const auto ms = anchorCallbackMs.load (std::memory_order_seq_cst);
        const auto epoch = anchorEpochFloor.load (std::memory_order_seq_cst);
        if (sequence != anchorSequence.load (std::memory_order_seq_cst)) continue;
        consumerAnchorFrame = frame; consumerAnchorMs = ms; consumerAnchorEpoch = epoch;
        haveConsumerAnchor = true;
        break;
    }
    if (! haveConsumerAnchor) return;
    const auto firstFrame = consumerAnchorFrame;
    const auto primaryMs = consumerAnchorMs;
    const auto epochFloor = consumerAnchorEpoch;
    const auto periodMs = 1000.0 * previousConsumerSamples / rate;
    if (previousConsumerMs > 0 && callbackMs < previousConsumerMs + periodMs * 0.5)
        callbackMs = previousConsumerMs + periodMs;
    // A producer may publish the second block of a burst before this callback.
    // Its sample-timeline anchor is then ahead; signed projection is valid while
    // committed-frame and released-ownership guards below still bound reads.
    if (! std::isfinite(callbackMs))
    { readNeedsReprime.store (true); return; }
    if (callbackMs - primaryMs > 500.0)
    {
        // A stopped consumer may have filled the ring and blocked publication of
        // a fresh anchor. Release committed history so the producer can resume.
        readFramePositionForWriter.store ((double) writeFrameIndex.load (std::memory_order_acquire),
                                         std::memory_order_release);
        readNeedsReprime.store (true);
        return;
    }
    if ((previousConsumerMs > 0 && callbackMs - previousConsumerMs > periodMs + std::max (0.5 * periodMs, 1.0))
        || consumerEpochFloor != epochFloor)
    {
        if (previousConsumerMs > 0) resyncCounter.fetch_add (1);
        readNeedsReprime.store (true);
        consumerEpochFloor = epochFloor;
    }
    previousConsumerMs = callbackMs; previousConsumerSamples = samples;
    const auto desired = OutputTransportTiming::readPosition (firstFrame, primaryMs, callbackMs,
        rate, deviceLatencySamples.load(), presentation);
    if (readNeedsReprime.exchange (false))
    { readFramePosition = desired; clockFollower.reset(); }
    const auto error = desired - readFramePosition;
    latestAlignmentErrorMs.store (1000.0 * error / rate);
    // A callback discontinuity must not leave a permanently offset queue. Mark
    // the resync and restart at the common timeline, not at an arbitrary fill.
    if (std::abs(error) > std::max (samples * 2, presentation))
    { readFramePosition = desired; clockFollower.reset(); resyncCounter.fetch_add(1); }
    const double ratio = clockFollower.update (desired - readFramePosition, rate, samples);
    const auto write = (double) writeFrameIndex.load (std::memory_order_acquire);
    // Once released to the producer, samples must never be read again, including
    // after a backwards phase correction. Silence until the new timeline catches up.
    const auto readableFloor = std::max (epochFloor, readFramePositionForWriter.load (std::memory_order_acquire));
    const auto end = readFramePosition + std::max (0, samples - 1) * ratio;
    if ((end >= 0 && std::floor(end) + 1 >= write)
        || (readFramePosition >= 0 && readFramePosition < write - ringCapacityFrames + 2))
    {
        underrunFrameCount.fetch_add ((std::uint64_t) samples);
        readNeedsReprime.store (true);
        readFramePositionForWriter.store (write, std::memory_order_release);
        return; // Output was cleared by the device callback; never emit stale history.
    }
    for (int sample = 0; sample < samples; ++sample)
    {
        // Negative source frames are scheduled startup silence, not frame zero.
        if (readFramePosition >= readableFloor)
            for (int channel = 0; channel < channels; ++channel)
                if (outputs[channel] != nullptr)
                    outputs[channel][sample] = channel < (int) ring.size()
                        ? readInterpolatedSample (channel, readFramePosition) : 0.0f;
        readFramePosition += ratio;
    }
    readFramePositionForWriter.store (std::max (readableFloor, std::min (write, std::floor (readFramePosition))), std::memory_order_release);
    latestBufferFillMs.store (1000.0 * std::max (0.0, write - readFramePosition) / rate);
    latestReadRatio.store (ratio); lastReadRatio = ratio;
}

AuxOutputDeviceSink::TimingSnapshot AuxOutputDeviceSink::getTimingSnapshot()
{
    const juce::ScopedLock callbackLock (deviceManager.getAudioCallbackLock());
    return { deviceBlockSize.load(), deviceLatencySamples.load(), timingRevision.load() };
}

void AuxOutputDeviceSink::setCommonPresentationFrames (int frames, std::uint64_t expectedTimingRevision,
                                                        bool resetPrimaryHistory)
{
    // A different sink restarted. Keep our queued frames on the same timeline.
    if (! resetPrimaryHistory && commonPresentationFrames.load() == frames
        && appliedTimingRevision.load() == expectedTimingRevision)
        return;
    const juce::ScopedLock callbackLock (deviceManager.getAudioCallbackLock());
    const juce::SpinLock::ScopedLockType ringLock (ringAccessLock);
    const ScopedRingMutation mutation (*this);
    commonPresentationFrames.store (std::max (0, frames));
    appliedTimingRevision.store (timingRevision.load() == expectedTimingRevision
        && (std::int64_t) frames + deviceBlockSize.load() + 4 < ringCapacityFrames
        ? expectedTimingRevision : std::numeric_limits<std::uint64_t>::max());
    resetRing();
}

void AuxOutputDeviceSink::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    deviceRecovery.deviceStarting();
    virtualAvrEndpoint.store(device && avr::isVirtualAvrOutput(device->getName().toWideCharPointer()),std::memory_order_release);
    if (device == nullptr)
        return;

    deviceSampleRate.store (device->getCurrentSampleRate(), std::memory_order_release);
    deviceBlockSize.store (device->getCurrentBufferSizeSamples());
    deviceLatencySamples.store (std::max (0, device->getOutputLatencyInSamples()));
    deviceChannelCount.store (device->getActiveOutputChannels().countNumberOfSetBits(), std::memory_order_release);
    const juce::SpinLock::ScopedLockType ringLock (ringAccessLock);
    const ScopedRingMutation mutation (*this);
    ensureRingCapacity (juce::jmax (1, primaryChannelCount.load (std::memory_order_acquire)),
                        device->getCurrentSampleRate());
    resetRing();
    timingRevision.fetch_add (1);
    running.store (true, std::memory_order_release);
}

void AuxOutputDeviceSink::audioDeviceStopped()
{
    deviceRecovery.deviceStopped();
    running.store (false, std::memory_order_release);
    deviceSampleRate.store (0.0, std::memory_order_release);
    // Keep the last configured channel width. A transient USB disconnect must
    // silence only this device, not renumber every later logical output.
    const juce::SpinLock::ScopedLockType ringLock (ringAccessLock);
    const ScopedRingMutation mutation (*this);
    resetRing();
}

bool AuxOutputDeviceSink::tryEnterRealtimeRingAccess() noexcept
{
    // The flag and active-reader count form one handshake across two atomics.
    // Sequential consistency is required here: it prevents the lifecycle
    // writer from observing zero readers while a reader simultaneously misses
    // the published mutation flag.
    if (ringMutationInProgress.load (std::memory_order_seq_cst))
        return false;

    activeRingCallbacks.fetch_add (1, std::memory_order_seq_cst);
    if (ringMutationInProgress.load (std::memory_order_seq_cst))
    {
        activeRingCallbacks.fetch_sub (1, std::memory_order_seq_cst);
        return false;
    }

    return true;
}

void AuxOutputDeviceSink::leaveRealtimeRingAccess() noexcept
{
    activeRingCallbacks.fetch_sub (1, std::memory_order_seq_cst);
}

void AuxOutputDeviceSink::beginRingMutation() noexcept
{
    ringMutationInProgress.store (true, std::memory_order_seq_cst);
    while (activeRingCallbacks.load (std::memory_order_seq_cst) != 0)
        juce::Thread::yield();
}

void AuxOutputDeviceSink::endRingMutation() noexcept
{
    ringMutationInProgress.store (false, std::memory_order_seq_cst);
}

void AuxOutputDeviceSink::ensureRingCapacity (int channelCount, double sampleRate)
{
    const auto safeChannelCount = juce::jlimit (1, maximumAssignedOutputChannels, channelCount);
    const auto safeSampleRate = juce::jlimit (8000.0, 384000.0,
                                               std::isfinite (sampleRate) && sampleRate > 0.0 ? sampleRate : 48000.0);
    const auto requestedFrames = juce::jmax (minimumRingCapacityFrames,
                                              (int) std::ceil (safeSampleRate * ringHistorySeconds));
    const auto requiredCapacityFrames = nextPowerOfTwo (requestedFrames);

    if ((int) ring.size() == safeChannelCount && ringCapacityFrames == requiredCapacityFrames)
        return;

    ring.assign ((size_t) safeChannelCount, std::vector<float> ((size_t) requiredCapacityFrames, 0.0f));
    ringCapacityFrames = requiredCapacityFrames;
    ringMask = (std::uint64_t) (ringCapacityFrames - 1);
    resetRing();
}

void AuxOutputDeviceSink::resetRing() noexcept
{
    readFramePosition = 0.0;
    lastReadRatio = 1.0;
    clockFollower.reset();
    producerEpochFloor = 0.0; producerDroppedBlock = false;
    haveConsumerAnchor = false;
    consumerEpochFloor = -1.0; previousConsumerMs = 0.0; previousConsumerSamples = 0;
    anchorSequence.store (0, std::memory_order_seq_cst);
    latestAlignmentErrorMs.store (0.0);
    writeFrameIndex.store (0, std::memory_order_release);
    readFramePositionForWriter.store (0.0, std::memory_order_release);
    readNeedsReprime.store (true, std::memory_order_release);
    latestBufferFillMs.store (0.0, std::memory_order_release);
    latestReadRatio.store (1.0, std::memory_order_release);
    latestSourceChannelOffset.store (0, std::memory_order_release);
    latestSourceChannelCount.store (0, std::memory_order_release);
}

float AuxOutputDeviceSink::readInterpolatedSample (int channel, double framePosition) const noexcept
{
    const auto base = (std::int64_t) std::floor (framePosition);
    const auto frac = (float) (framePosition - (double) base);
    const auto slotA = (size_t) (((std::uint64_t) base) & ringMask);
    const auto slotB = (size_t) (((std::uint64_t) (base + 1)) & ringMask);
    const auto a = ring[(size_t) channel][slotA];
    const auto b = ring[(size_t) channel][slotB];
    return a + (b - a) * frac;
}

bool AuxOutputDeviceSink::ratesMatch() const noexcept
{
    const auto primaryRate = primarySampleRate.load (std::memory_order_acquire);
    const auto auxRate = deviceSampleRate.load (std::memory_order_acquire);
    return primaryRate > 0.0 && auxRate > 0.0 && std::abs (primaryRate - auxRate) < 1.0;
}
} // namespace xtc
