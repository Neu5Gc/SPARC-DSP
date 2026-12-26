#include "WasapiLoopbackCapture.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propidl.h>
#elif JUCE_MAC
#include "Audio/Loopback/CoreAudioProcessTap.h"
#endif

namespace xtc
{
namespace
{
#if JUCE_WINDOWS
template <typename Type>
void releaseCom (Type*& pointer) noexcept
{
    if (pointer != nullptr)
    {
        pointer->Release();
        pointer = nullptr;
    }
}

struct ComApartment final
{
    ComApartment()
    {
        const auto result = CoInitializeEx (nullptr, COINIT_MULTITHREADED);
        shouldUninitialize = (result == S_OK || result == S_FALSE);
    }

    ~ComApartment()
    {
        if (shouldUninitialize)
            CoUninitialize();
    }

    bool shouldUninitialize = false;
};

juce::String hresultToString (HRESULT result)
{
    return "HRESULT 0x" + juce::String::toHexString ((int) result);
}

juce::String wideStringToJuce (const wchar_t* text)
{
    return text != nullptr ? juce::String (text) : juce::String {};
}

juce::String readDeviceName (IMMDevice& device)
{
    IPropertyStore* properties = nullptr;
    if (FAILED (device.OpenPropertyStore (STGM_READ, &properties)) || properties == nullptr)
        return {};

    PROPVARIANT value;
    PropVariantInit (&value);
    juce::String name;

    if (SUCCEEDED (properties->GetValue (PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR)
        name = wideStringToJuce (value.pwszVal);

    PropVariantClear (&value);
    properties->Release();
    return name;
}

juce::String readDeviceId (IMMDevice& device)
{
    LPWSTR id = nullptr;
    juce::String result;

    if (SUCCEEDED (device.GetId (&id)) && id != nullptr)
    {
        result = wideStringToJuce (id);
        CoTaskMemFree (id);
    }

    return result;
}

IMMDeviceEnumerator* createDeviceEnumerator (juce::String& error)
{
    IMMDeviceEnumerator* enumerator = nullptr;
    const auto result = CoCreateInstance (__uuidof (MMDeviceEnumerator),
                                          nullptr,
                                          CLSCTX_ALL,
                                          __uuidof (IMMDeviceEnumerator),
                                          reinterpret_cast<void**> (&enumerator));

    if (FAILED (result) || enumerator == nullptr)
        error = "Could not create Windows audio device enumerator (" + hresultToString (result) + ").";

    return enumerator;
}

bool isSampleRateClose (double a, double b) noexcept
{
    return std::abs (a - b) < 1.0;
}

float readSampleAsFloat (const std::uint8_t* frame,
                         int channel,
                         const WAVEFORMATEX& format,
                         const WAVEFORMATEXTENSIBLE* extensible) noexcept
{
    const auto bitsPerSample = (int) format.wBitsPerSample;
    const auto bytesPerFrame = (int) format.nBlockAlign;
    const auto bytesPerSample = juce::jmax (1, bytesPerFrame / juce::jmax (1, (int) format.nChannels));
    const auto* sample = frame + channel * bytesPerSample;
    const auto tag = extensible != nullptr ? extensible->SubFormat : GUID {};

    const auto isFloat = format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT
                      || (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && tag == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    const auto isPcm = format.wFormatTag == WAVE_FORMAT_PCM
                    || (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && tag == KSDATAFORMAT_SUBTYPE_PCM);

    if (isFloat && bitsPerSample == 32)
    {
        float value = 0.0f;
        std::memcpy (&value, sample, sizeof (value));
        return std::isfinite (value) ? value : 0.0f;
    }

    if (! isPcm)
        return 0.0f;

    if (bitsPerSample == 16)
    {
        std::int16_t value = 0;
        std::memcpy (&value, sample, sizeof (value));
        return (float) value / 32768.0f;
    }

    if (bitsPerSample == 24)
    {
        std::int32_t value = ((std::int32_t) sample[0])
                           | ((std::int32_t) sample[1] << 8)
                           | ((std::int32_t) sample[2] << 16);
        if ((value & 0x00800000) != 0)
            value |= ~0x00ffffff;
        return (float) value / 8388608.0f;
    }

    if (bitsPerSample == 32)
    {
        std::int32_t value = 0;
        std::memcpy (&value, sample, sizeof (value));
        return (float) ((double) value / 2147483648.0);
    }

    return 0.0f;
}
#endif

float sanitiseInput (float sample) noexcept
{
    return std::isfinite (sample) ? juce::jlimit (-8.0f, 8.0f, sample) : 0.0f;
}
} // namespace

WasapiLoopbackCapture::WasapiLoopbackCapture()
    : juce::Thread ("SPARC DSP input capture")
{
    for (auto& channel : ring)
        channel.assign ((size_t) ringCapacityFrames, 0.0f);
}

WasapiLoopbackCapture::~WasapiLoopbackCapture()
{
    // A bounded stop may leave a driver call in flight. The derived storage
    // must outlive that call; the base Thread destructor runs too late.
    stop (-1);
}

bool WasapiLoopbackCapture::isSupported() noexcept
{
#if JUCE_WINDOWS
    return true;
#elif JUCE_MAC
    return CoreAudioProcessTap::isSupported();
#else
    return false;
#endif
}

std::vector<LoopbackCaptureDevice> WasapiLoopbackCapture::enumerateDevices(WasapiSourceKind kind)
{
    std::vector<LoopbackCaptureDevice> devices;

#if JUCE_WINDOWS
    ComApartment apartment;
    juce::String error;
    auto* enumerator = createDeviceEnumerator (error);
    if (enumerator == nullptr)
        return devices;

    juce::String defaultId;
    IMMDevice* defaultDevice = nullptr;
    const auto flow = kind == WasapiSourceKind::renderLoopback ? eRender : eCapture;
    if (SUCCEEDED (enumerator->GetDefaultAudioEndpoint (flow, eConsole, &defaultDevice)) && defaultDevice != nullptr)
    {
        defaultId = readDeviceId (*defaultDevice);
        defaultDevice->Release();
    }

    IMMDeviceCollection* collection = nullptr;
    if (SUCCEEDED (enumerator->EnumAudioEndpoints (flow, DEVICE_STATE_ACTIVE, &collection)) && collection != nullptr)
    {
        UINT count = 0;
        collection->GetCount (&count);

        for (UINT index = 0; index < count; ++index)
        {
            IMMDevice* device = nullptr;
            if (FAILED (collection->Item (index, &device)) || device == nullptr)
                continue;

            LoopbackCaptureDevice entry;
            entry.id = readDeviceId (*device);
            entry.name = readDeviceName (*device);
            entry.isDefault = entry.id.isNotEmpty() && entry.id == defaultId;

            if (entry.name.isEmpty())
                entry.name = flow == eCapture ? "Windows input device" : "Windows playback device";

            devices.push_back (entry);
            device->Release();
        }

        collection->Release();
    }

    enumerator->Release();
#elif JUCE_MAC
    if (kind == WasapiSourceKind::renderLoopback)
        devices = CoreAudioProcessTap::enumerateOutputDevices();
#else
    juce::ignoreUnused (kind);
#endif

    return devices;
}

bool WasapiLoopbackCapture::start (const juce::String& deviceId,
                                   double expectedSampleRate,
                                   double requestedLatencyMs,
                                   double effectiveLatencyMs,
                                   double outputCallbackMs,
                                   juce::String& error, WasapiSourceKind kind)
{
    error.clear();
    if (isThreadRunning())
    {
        error = juce::String::fromUTF8("입력 중지 후 다시 연결하세요.");
        setLastError (error);
        return false;
    }

    if (! isSupported() && ! (workerTestHooks != nullptr && workerTestHooks->run != nullptr))
    {
        error = juce::String::fromUTF8("시스템 재생음을 지원하지 않습니다. 물리 입력을 선택하세요.");
        setLastError (error);
        return false;
    }

#if JUCE_MAC
    if (kind != WasapiSourceKind::renderLoopback && ! (workerTestHooks != nullptr && workerTestHooks->run != nullptr))
    {
        error = juce::String::fromUTF8("macOS에서는 주 오디오 장치의 입력을 선택하세요.");
        setLastError (error);
        return false;
    }
#endif

    if (!std::isfinite(expectedSampleRate) || expectedSampleRate <= 0.0
        || !std::isfinite(requestedLatencyMs) || !std::isfinite(effectiveLatencyMs) || !std::isfinite(outputCallbackMs))
    {
        error = juce::String::fromUTF8("출력 샘플레이트와 입력 지연 설정을 확인하세요.");
        setLastError (error);
        return false;
    }

    requestedDeviceId = deviceId;
    requestedKind=kind;
    requestedSampleRate = expectedSampleRate;
    const auto boundedRequestedLatencyMs = juce::jlimit (5.0, 40.0, requestedLatencyMs);
    requestedTargetLatencyMs.store (boundedRequestedLatencyMs, std::memory_order_release);
    effectiveTargetLatencyMs.store (juce::jlimit (5.0, 250.0, juce::jmax (boundedRequestedLatencyMs, effectiveLatencyMs)),
                                    std::memory_order_release);
    requestedOutputCallbackMs.store (juce::jmax (0.0, outputCallbackMs), std::memory_order_release);
    requested.store (true, std::memory_order_release);
    setCaptureRunning (false);
    runningSampleRate.store (0.0, std::memory_order_release);
    sourceChannelCount.store (0, std::memory_order_release);
    capturedFrameCount.store (0, std::memory_order_release);
    underrunFrameCount.store (0, std::memory_order_release);
    underrunEventCount.store (0, std::memory_order_release);
    resyncCounter.store (0, std::memory_order_release);
    priming.store (true, std::memory_order_release);
    idle.store (false, std::memory_order_release);
    selfProcessExcluded.store (false, std::memory_order_release);
    externalPeakLeft = 0.0f;
    externalPeakRight = 0.0f;
    latestPeakLeft.store (0.0f, std::memory_order_release);
    latestPeakRight.store (0.0f, std::memory_order_release);
    latestBufferFillMs.store (0.0, std::memory_order_release);
    latestReadRatio.store (1.0, std::memory_order_release);
    resetRing();
    {
        const juce::ScopedLock lock(diagnosticsLock);
        currentDeviceName.clear();
        lastErrorMessage.clear();
    }

    const auto started = workerTestHooks != nullptr && workerTestHooks->failStart
        ? false : startThread (juce::Thread::Priority::high);
    if (! started)
    {
        requested.store (false, std::memory_order_release);
        priming.store (false, std::memory_order_release);
        error = juce::String::fromUTF8("오디오 입력을 시작할 수 없습니다. 다시 연결하세요.");
        setLastError (error);
        return false;
    }
    return true;
}

void WasapiLoopbackCapture::setCaptureRunning (bool live) noexcept
{
    // The producer and the control thread may both observe the same stop.
    auto generation = getFormatGeneration();
    while ((generation & 1u) != (live ? 1u : 0u))
        if (formatGeneration.compare_exchange_weak (generation, generation + 1u, std::memory_order_acq_rel))
            break;
}

bool WasapiLoopbackCapture::stop (int timeoutMs)
{
    requested.store (false, std::memory_order_release);
    setCaptureRunning (false);

    if (isThreadRunning())
    {
        signalThreadShouldExit();
        notify();
        if (workerTestHooks != nullptr && workerTestHooks->joining != nullptr)
            workerTestHooks->joining (workerTestHooks->context);
        if (! waitForThreadToExit (timeoutMs))
        {
            setLastError (juce::String::fromUTF8("오디오 입력을 중지하고 있습니다. 잠시 후 다시 연결하세요."));
            return false;
        }
    }

    runningSampleRate.store (0.0, std::memory_order_release);
    sourceChannelCount.store (0, std::memory_order_release);
    requestReadReprime();
    priming.store (false, std::memory_order_release);
    idle.store (false, std::memory_order_release);
    return true;
}

void WasapiLoopbackCapture::readInto (juce::AudioBuffer<float>& destination, int numSamples, bool measurementInProgress) noexcept
{
    destination.clear();
    if (requestedKind == WasapiSourceKind::measurementCapture)
    {
        readNativeMeasurement (destination, numSamples, measurementInProgress);
        return;
    }
    const auto measurementContinuity = measurementDiscontinuityCount();
    measurementReadReady.store (false, std::memory_order_release);

    if (! requested.load (std::memory_order_acquire) || ! captureRunning() || numSamples <= 0)
        return;

    const auto sampleRate = runningSampleRate.load (std::memory_order_acquire);
    if (sampleRate <= 0.0)
        return;

    constexpr double maxRatioDeviation = 0.0015;
    // Linear interpolation needs the next source sample even at an integer
    // position. Reserve a whole callback plus one capture delivery interval at
    // the fastest drift ratio. Different packet/block phases can otherwise
    // exhaust max(packet, block) before the next packet arrives.
    const auto deliveryFrames = (double) numSamples
        + (double) maximumPlaybackPacketFrames.load (std::memory_order_acquire);
    const auto minimumBlockFillFrames = std::ceil (deliveryFrames * (1.0 + maxRatioDeviation)) + 2.0;
    const auto maximumFillFrames = (double) ringCapacityFrames - 4.0;
    if (numSamples > destination.getNumSamples() || minimumBlockFillFrames > maximumFillFrames)
    {
        requestReadReprime();
        priming.store (true, std::memory_order_release);
        idle.store (false, std::memory_order_release);
        return;
    }

    const auto targetLatencySeconds = effectiveTargetLatencyMs.load (std::memory_order_acquire) * 0.001;
    const auto targetFillFrames = juce::jlimit (minimumBlockFillFrames, maximumFillFrames,
                                               std::ceil (targetLatencySeconds * sampleRate));
    latestPlaybackTargetLatencyMs.store (1000.0 * targetFillFrames / sampleRate, std::memory_order_release);
    const auto minFillFrames = juce::jmax (0.0025 * sampleRate, targetFillFrames * 0.25);
    const auto maxFillFrames = juce::jmax (targetFillFrames + 0.005 * sampleRate, targetFillFrames * 2.0);

    const auto writeFrame = writeFrameIndex.load (std::memory_order_acquire);
    const auto previousObservedWriteFrame = lastReadObservedWriteFrameIndex.exchange (writeFrame, std::memory_order_acq_rel);
    const auto noNewLoopbackFrames = writeFrame == previousObservedWriteFrame;
    const auto writeIndex = (double) writeFrame;

    if (readNeedsReprime.load (std::memory_order_acquire))
    {
        const auto reprimeStartFrame = reprimeAfterWriteFrameIndex.load (std::memory_order_acquire);
        const auto freshFrames = writeFrame >= reprimeStartFrame
            ? (double) (writeFrame - reprimeStartFrame)
            : 0.0;
        if (freshFrames < targetFillFrames)
        {
            // Waiting for the initial loopback buffer is a priming state, not
            // a stream underrun. Counting it per callback makes diagnostics
            // explode while Windows is simply not delivering packets yet.
            // WASAPI input can stop delivering packets when the selected
            // playback endpoint is silent. That is a valid silent input, not
            // a stream underrun, so expose it separately as idle.
            idle.store (noNewLoopbackFrames, std::memory_order_release);
            priming.store (! noNewLoopbackFrames, std::memory_order_release);
            latestBufferFillMs.store (1000.0 * freshFrames / sampleRate, std::memory_order_release);
            latestReadRatio.store (1.0, std::memory_order_release);
            return;
        }

        // Never seek behind the point where reprime was requested. Otherwise a
        // silent endpoint resuming after a long run can replay old ring content.
        readPositionFrames = juce::jmax ((double) reprimeStartFrame,
                                         writeIndex - targetFillFrames);
        lastReadRatio = 1.0;
        readNeedsReprime.store (false, std::memory_order_release);
        priming.store (false, std::memory_order_release);
        idle.store (false, std::memory_order_release);
    }

    auto availableFrames = writeIndex - readPositionFrames;
    if (availableFrames < 2.0)
    {
        if (noNewLoopbackFrames)
        {
            idle.store (true, std::memory_order_release);
            priming.store (false, std::memory_order_release);
            latestBufferFillMs.store (0.0, std::memory_order_release);
            latestReadRatio.store (1.0, std::memory_order_release);
            requestReadReprime();
            return;
        }

        recordUnderrun (numSamples);
        requestReadReprime();
        recoveryFadeSamples = 128;
        priming.store (true, std::memory_order_release);
        idle.store (false, std::memory_order_release);
        return;
    }

    idle.store (false, std::memory_order_release);

    // Drift correction cannot remove seconds of backlog after a stalled
    // consumer. Keep normal packet/block variation, but recover live input
    // once fill exceeds four targets (at least 100 ms / target + four blocks).
    const auto recoveryFillFrames = std::min ((double) ringCapacityFrames - 4.0,
        std::max ({ targetFillFrames * 4.0, targetFillFrames + 4.0 * numSamples, sampleRate * 0.1 }));
    if (availableFrames > recoveryFillFrames)
    {
        recordMeasurementDiscontinuity();
        readPositionFrames = juce::jmax (0.0, writeIndex - targetFillFrames);
        availableFrames = writeIndex - readPositionFrames;
        lastReadRatio = 1.0;
        recoveryFadeSamples = 128;
        resyncCounter.fetch_add (1, std::memory_order_acq_rel);
    }

    const auto errorFrames = availableFrames - targetFillFrames;
    const auto correction = juce::jlimit (-maxRatioDeviation,
                                          maxRatioDeviation,
                                          errorFrames / juce::jmax (1.0, sampleRate * 2.0));
    auto readRatio = 1.0 + correction;

    if (availableFrames < minFillFrames)
        readRatio = 1.0 - maxRatioDeviation;
    else if (availableFrames > maxFillFrames)
        readRatio = 1.0 + maxRatioDeviation;

    readRatio = 0.98 * lastReadRatio + 0.02 * readRatio;
    lastReadRatio = readRatio;

    const auto channelsToRender = juce::jmin (destination.getNumChannels(), getCapturedChannelCount());
    const auto firstRenderedFrame = readPositionFrames;

    int rendered = 0;
    for (; rendered < numSamples; ++rendered)
    {
        const auto currentWrite = (double) writeFrameIndex.load (std::memory_order_acquire);
        if ((currentWrite - readPositionFrames) < 2.0)
            break;

        const auto gain = recoveryFadeSamples > 0 ? (128 - recoveryFadeSamples--) / 128.0f : 1.0f;
        for (int channel = 0; channel < channelsToRender; ++channel)
            destination.getWritePointer (channel)[rendered] = gain * readInterpolatedSample (channel, readPositionFrames);

        readPositionFrames += readRatio;
    }

    // A suspended reader may have been lapped during this copy. Slot loads
    // are atomic, but the block may contain more than one generation.
    if (workerTestHooks != nullptr && workerTestHooks->beforeReadValidation != nullptr)
        workerTestHooks->beforeReadValidation (*this, workerTestHooks->context);
    if (writeFrameIndex.load(std::memory_order_acquire) - (std::uint64_t) firstRenderedFrame >= ringCapacityFrames)
    {
        destination.clear();
        requestReadReprime();
        priming.store(true);
        recoveryFadeSamples = 128;
        resyncCounter.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (rendered < numSamples)
    {
        // Only a failed/partial block is altered. Taper its available tail to
        // exact silence before the pre-cleared gap, then fade fresh recovery
        // in through the same bounded path used for a backlog seek. No stale
        // samples are synthesized while priming or during prolonged idle.
        const auto fadeFrames = std::min (128, rendered);
        for (int channel = 0; channel < channelsToRender; ++channel)
        {
            auto* tail = destination.getWritePointer (channel) + rendered - fadeFrames;
            for (int n = 0; n < fadeFrames; ++n)
                tail[n] *= (float) (fadeFrames - 1 - n) / (float) std::max (1, fadeFrames - 1);
        }
        recoveryFadeSamples = 128;
        const auto currentWrite = writeFrameIndex.load (std::memory_order_acquire);
        // A packet received since the preceding callback can still be too
        // short. That is a stream underrun, not an idle endpoint just because
        // no additional packet arrived during this particular copy loop.
        if (noNewLoopbackFrames && currentWrite == writeFrame)
        {
            idle.store (true, std::memory_order_release);
            priming.store (false, std::memory_order_release);
        }
        else
        {
            recordUnderrun (numSamples - rendered);
            priming.store (true, std::memory_order_release);
            idle.store (false, std::memory_order_release);
        }
        requestReadReprime();
    }

    const auto fillMs = sampleRate > 0.0
        ? 1000.0 * juce::jmax (0.0, writeIndex - readPositionFrames) / sampleRate
        : 0.0;
    latestBufferFillMs.store (fillMs, std::memory_order_release);
    latestReadRatio.store (readRatio, std::memory_order_release);
    // This scalar publication does not qualify independent capture/output
    // clocks as sample locked. The caller must track the continuity token for
    // the complete measurement and retain independent-clock timing provenance.
    measurementReadyContinuity.store (measurementContinuity, std::memory_order_release);
    measurementReadReady.store (rendered == numSamples && channelsToRender > 0
                                && firstRenderedFrame >= (double) measurementValidFromFrame.load (std::memory_order_acquire),
                                std::memory_order_release);
}

void WasapiLoopbackCapture::readNativeMeasurement (juce::AudioBuffer<float>& destination, int numSamples,
                                                    bool capturing) noexcept
{
    measurementReadReady.store (false, std::memory_order_release);
    const auto channels = std::min (getCapturedChannelCount(), destination.getNumChannels());
    const auto rate = runningSampleRate.load (std::memory_order_acquire);
    if (! requested.load() || ! captureRunning() || channels == 0 || rate <= 0.0
        || numSamples <= 0 || numSamples > destination.getNumSamples())
        return;

    const auto token = measurementDiscontinuityCount();
    const auto end = writeFrameIndex.load (std::memory_order_acquire);
    auto first = nativeReadFrame.load (std::memory_order_relaxed);
    const auto validFrom = measurementValidFromFrame.load (std::memory_order_acquire);
    if (validFrom > end) return; // a new packet arrived after this block snapshot
    const auto count = static_cast<std::uint64_t> (numSamples);
    const auto target = std::max (count, static_cast<std::uint64_t> (
        std::ceil (effectiveTargetLatencyMs.load() * rate * 0.001)));

    if (first < validFrom || (!capturing && end - first > target * 3))
    {
        // A reported gap (or an idle backlog) starts a fresh measurement interval.
        first = std::max (validFrom, end > target ? end - target : 0);
        nativeReadFrame.store (first, std::memory_order_release);
        readNeedsReprime.store (true);
    }
    const auto available = end - first;
    const auto reprime = readNeedsReprime.load();
    if (available < (reprime ? target : count))
    {
        if (!reprime)
        {
            recordUnderrun (numSamples - static_cast<int> (available));
            requestReadReprime();
            nativeReadFrame.store (end, std::memory_order_release);
        }
        priming.store (true);
        return;
    }

    const int slot = static_cast<int> (first & ringMask);
    const int head = std::min (numSamples, ringCapacityFrames - slot);
    for (int ch = 0; ch < channels; ++ch)
    {
        const auto& samples = ring[static_cast<size_t> (ch)];
        auto* out = destination.getWritePointer (ch);
        std::copy_n (samples.data() + slot, head, out);
        std::copy_n (samples.data(), numSamples - head, out + head);
    }
    nativeReadFrame.store (first + count, std::memory_order_release);
    latestBufferFillMs.store (1000.0 * static_cast<double> (available - count) / rate);
    readNeedsReprime.store (false);
    priming.store (false);
    idle.store (false);
    measurementReadyContinuity.store (token, std::memory_order_release);
    measurementReadReady.store (true, std::memory_order_release);
}

void WasapiLoopbackCapture::noteMeasurementPacket (std::uint64_t position, unsigned frames,
                                                    bool positionValid, bool discontinuity) noexcept
{
    if (discontinuity || !positionValid || (packetPositionKnown && position != nextPacketPosition))
        recordCaptureDiscontinuity();
    packetPositionKnown = positionValid;
    nextPacketPosition = position + frames;
}

std::uint64_t WasapiLoopbackCapture::measurementDiscontinuityCount() const noexcept
{
    return measurementDiscontinuities.load (std::memory_order_acquire);
}

bool WasapiLoopbackCapture::measurementStreamReady() const noexcept
{
    return requested.load (std::memory_order_acquire)
        && captureRunning()
        && sourceChannelCount.load (std::memory_order_acquire) > 0
        && runningSampleRate.load (std::memory_order_acquire) > 0.0
        && ! readNeedsReprime.load (std::memory_order_acquire)
        && measurementReadReady.load (std::memory_order_acquire)
        && measurementReadyContinuity.load (std::memory_order_acquire) == measurementDiscontinuityCount();
}

int WasapiLoopbackCapture::getCapturedChannelCount() const noexcept
{
    // A tap format change can stop the producer before stop() joins it.
    // Only the historical count remains valid between capture sessions.
    if (! requested.load (std::memory_order_acquire) || ! captureRunning())
        return 0;
    return juce::jlimit (0,
                         maximumCapturedChannels,
                         sourceChannelCount.load (std::memory_order_acquire));
}

int WasapiLoopbackCapture::getLastKnownCapturedChannelCount() const noexcept
{
    return juce::jlimit (0,
                         maximumCapturedChannels,
                         lastKnownSourceChannelCount.load (std::memory_order_acquire));
}

LoopbackCaptureDiagnostics WasapiLoopbackCapture::getDiagnostics() const
{
    LoopbackCaptureDiagnostics diagnostics;
    diagnostics.supported = isSupported();
    diagnostics.requested = requested.load (std::memory_order_acquire);
    diagnostics.running = diagnostics.requested && captureRunning();
    diagnostics.sampleRate = runningSampleRate.load (std::memory_order_acquire);
    diagnostics.sourceChannels = getCapturedChannelCount();
    diagnostics.requestedTargetLatencyMs = requestedTargetLatencyMs.load (std::memory_order_acquire);
    diagnostics.effectiveTargetLatencyMs = targetLatencyMs();
    diagnostics.outputCallbackMs = requestedOutputCallbackMs.load (std::memory_order_acquire);
    diagnostics.bufferFillMs = latestBufferFillMs.load (std::memory_order_acquire);
    diagnostics.readRatio = latestReadRatio.load (std::memory_order_acquire);
    diagnostics.capturedFrames = capturedFrameCount.load (std::memory_order_acquire);
    diagnostics.underrunFrames = underrunFrameCount.load (std::memory_order_acquire);
    diagnostics.underrunEvents = underrunEventCount.load (std::memory_order_acquire);
    diagnostics.resyncCount = resyncCounter.load (std::memory_order_acquire);
    diagnostics.priming = priming.load (std::memory_order_acquire);
    diagnostics.idle = idle.load (std::memory_order_acquire);
    diagnostics.selfProcessExcluded = selfProcessExcluded.load (std::memory_order_acquire);
    diagnostics.latestPeakAbs = { latestPeakLeft.load (std::memory_order_acquire),
                                  latestPeakRight.load (std::memory_order_acquire) };

    const juce::ScopedLock lock (diagnosticsLock);
    diagnostics.deviceName = currentDeviceName;
    diagnostics.lastError = lastErrorMessage;
    return diagnostics;
}

void WasapiLoopbackCapture::run()
{
    if (workerTestHooks != nullptr && workerTestHooks->run != nullptr)
    {
        workerTestHooks->run (*this, workerTestHooks->context);
        return;
    }
#if JUCE_WINDOWS
    ComApartment apartment;
    juce::String error;
    auto* enumerator = createDeviceEnumerator (error);
    if (enumerator == nullptr)
    {
        setLastError (error);
        return;
    }

    IMMDevice* device = nullptr;
    if (requestedDeviceId.isNotEmpty())
    {
        const auto wideId = requestedDeviceId.toWideCharPointer();
        const auto result = enumerator->GetDevice (wideId, &device);
        if (FAILED (result) || device == nullptr)
            error = "Could not open selected WASAPI input device (" + hresultToString (result) + ").";
    }
    else
    {
        const auto result = enumerator->GetDefaultAudioEndpoint (requestedKind==WasapiSourceKind::renderLoopback?eRender:eCapture, eConsole, &device);
        if (FAILED (result) || device == nullptr)
            error = "Could not open default Windows input source (" + hresultToString (result) + ").";
    }

    if (device == nullptr)
    {
        setLastError (error);
        enumerator->Release();
        return;
    }

    {
        const juce::ScopedLock lock (diagnosticsLock);
        currentDeviceName = readDeviceName (*device);
    }

    IMMEndpoint* endpoint=nullptr; EDataFlow flow=eAll;
    const auto flowResult=device->QueryInterface(__uuidof(IMMEndpoint),reinterpret_cast<void**>(&endpoint));
    if(SUCCEEDED(flowResult)&&endpoint)endpoint->GetDataFlow(&flow);
    releaseCom(endpoint);
    if(flow!=(requestedKind==WasapiSourceKind::renderLoopback?eRender:eCapture))
    {setLastError("Selected Windows device does not match the input type.");releaseCom(device);releaseCom(enumerator);return;}

    IAudioClient* audioClient = nullptr;
    auto result = device->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**> (&audioClient));
    if (FAILED (result) || audioClient == nullptr)
    {
        setLastError ("Could not activate WASAPI input audio client (" + hresultToString (result) + ").");
        releaseCom (device);
        releaseCom (enumerator);
        return;
    }

    WAVEFORMATEX* mixFormat = nullptr;
    result = audioClient->GetMixFormat (&mixFormat);
    if (FAILED (result) || mixFormat == nullptr)
    {
        setLastError ("Could not read WASAPI input mix format (" + hresultToString (result) + ").");
        releaseCom (audioClient);
        releaseCom (device);
        releaseCom (enumerator);
        return;
    }

    const auto loopbackSampleRate = (double) mixFormat->nSamplesPerSec;
    if (! isSampleRateClose (loopbackSampleRate, requestedSampleRate))
    {
        setLastError ("Windows input source is " + juce::String (loopbackSampleRate, 0)
                    + " Hz but SPARC output is " + juce::String (requestedSampleRate, 0)
                    + " Hz. Set this source device format in Windows to "
                    + juce::String (requestedSampleRate, 0) + " Hz.");
        CoTaskMemFree (mixFormat);
        releaseCom (audioClient);
        releaseCom (device);
        releaseCom (enumerator);
        return;
    }

    if (mixFormat->nChannels < 1)
    {
        setLastError ("Selected WASAPI input source exposes no channels.");
        CoTaskMemFree (mixFormat);
        releaseCom (audioClient);
        releaseCom (device);
        releaseCom (enumerator);
        return;
    }

    constexpr REFERENCE_TIME bufferDuration100ns = 1000000; // 100 ms
    result = audioClient->Initialize (AUDCLNT_SHAREMODE_SHARED,
                                      requestedKind==WasapiSourceKind::renderLoopback?AUDCLNT_STREAMFLAGS_LOOPBACK:0,
                                      bufferDuration100ns,
                                      0,
                                      mixFormat,
                                      nullptr);

    if (FAILED (result))
    {
        setLastError ("Could not initialize WASAPI shared input stream (" + hresultToString (result) + ").");
        CoTaskMemFree (mixFormat);
        releaseCom (audioClient);
        releaseCom (device);
        releaseCom (enumerator);
        return;
    }

    IAudioCaptureClient* captureClient = nullptr;
    result = audioClient->GetService (__uuidof (IAudioCaptureClient), reinterpret_cast<void**> (&captureClient));
    if (FAILED (result) || captureClient == nullptr)
    {
        setLastError ("Could not access WASAPI input capture client (" + hresultToString (result) + ").");
        CoTaskMemFree (mixFormat);
        releaseCom (audioClient);
        releaseCom (device);
        releaseCom (enumerator);
        return;
    }

    result = audioClient->Start();
    if (FAILED (result))
    {
        setLastError ("Could not start WASAPI input capture (" + hresultToString (result) + ").");
        releaseCom (captureClient);
        CoTaskMemFree (mixFormat);
        releaseCom (audioClient);
        releaseCom (device);
        releaseCom (enumerator);
        return;
    }

    runningSampleRate.store (loopbackSampleRate, std::memory_order_release);
    const auto capturedChannels = juce::jmin ((int) mixFormat->nChannels, maximumCapturedChannels);
    sourceChannelCount.store (capturedChannels, std::memory_order_release);
    lastKnownSourceChannelCount.store (capturedChannels, std::memory_order_release);
    setCaptureRunning (true);
    const auto* extensible = mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE
        ? reinterpret_cast<const WAVEFORMATEXTENSIBLE*> (mixFormat)
        : nullptr;
    float peakLeft = 0.0f;
    float peakRight = 0.0f;

    while (! threadShouldExit())
    {
        UINT32 packetLength = 0;
        result = captureClient->GetNextPacketSize (&packetLength);
        if (FAILED (result))
        {
            setLastError ("WASAPI input packet query failed (" + hresultToString (result) + ").");
            break;
        }

        while (packetLength > 0 && ! threadShouldExit())
        {
            BYTE* data = nullptr;
            UINT32 framesAvailable = 0;
            DWORD flags = 0;
            UINT64 devicePosition = 0;
            const bool measuring = requestedKind == WasapiSourceKind::measurementCapture;
            result = captureClient->GetBuffer (&data, &framesAvailable, &flags, measuring ? &devicePosition : nullptr, nullptr);
            if (FAILED (result))
            {
                recordCaptureDiscontinuity();
                setLastError ("WASAPI input buffer read failed (" + hresultToString (result) + ").");
                packetLength = 0;
                break;
            }

            // Windows can report dropped device packets even when our FIFO
            // still has enough frames. Preserve playback recovery policy, but
            // never let a measurement silently accept that missing interval.
            bool keepPacket = true;
            if (!measuring)
                maximumPlaybackPacketFrames.store (std::max (maximumPlaybackPacketFrames.load (std::memory_order_relaxed),
                                                              (unsigned) framesAvailable),
                                                    std::memory_order_release);
            if (measuring && framesAvailable > 0)
            {
                const auto buffered = writeFrameIndex.load (std::memory_order_relaxed)
                                    - nativeReadFrame.load (std::memory_order_acquire);
                keepPacket = buffered + framesAvailable <= ringCapacityFrames
                          && (data != nullptr || (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
                noteMeasurementPacket (devicePosition, framesAvailable,
                    (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) == 0,
                    !keepPacket || (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0);
            }
            else if ((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0)
                recordCaptureDiscontinuity();

            if (keepPacket && ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr))
            {
                const std::array<float, maximumCapturedChannels> silentFrame {};
                for (UINT32 frame = 0; frame < framesAvailable; ++frame)
                    writeFrame (silentFrame, capturedChannels);
            }
            else if (keepPacket)
            {
                const auto channelCount = (int) mixFormat->nChannels;
                const auto blockAlign = (int) mixFormat->nBlockAlign;

                for (UINT32 frame = 0; frame < framesAvailable; ++frame)
                {
                    const auto* frameData = data + (size_t) frame * (size_t) blockAlign;
                    std::array<float, maximumCapturedChannels> samples {};
                    for (int channel = 0; channel < capturedChannels; ++channel)
                        samples[(size_t) channel] = sanitiseInput (readSampleAsFloat (frameData,
                                                                                     channel,
                                                                                     *mixFormat,
                                                                                     extensible));
                    const auto left = samples[0];
                    const auto right = channelCount > 1 ? samples[1] : left;
                    peakLeft = juce::jmax (peakLeft * 0.9995f, std::abs (left));
                    peakRight = juce::jmax (peakRight * 0.9995f, std::abs (right));
                    writeFrame (samples, capturedChannels);
                }
            }

            latestPeakLeft.store (peakLeft, std::memory_order_release);
            latestPeakRight.store (peakRight, std::memory_order_release);
            result = captureClient->ReleaseBuffer (framesAvailable);
            if (FAILED (result))
            {
                recordCaptureDiscontinuity();
                setLastError ("WASAPI input buffer release failed (" + hresultToString (result) + ").");
                break;
            }

            result = captureClient->GetNextPacketSize (&packetLength);
            if (FAILED (result))
            {
                setLastError ("WASAPI input packet query failed (" + hresultToString (result) + ").");
                packetLength = 0;
                break;
            }
        }

        wait (2);
    }

    setCaptureRunning (false);
    audioClient->Stop();
    releaseCom (captureClient);
    CoTaskMemFree (mixFormat);
    releaseCom (audioClient);
    releaseCom (device);
    releaseCom (enumerator);
#elif JUCE_MAC
    if (requestedKind.load (std::memory_order_acquire) != WasapiSourceKind::renderLoopback)
    {
        setLastError (juce::String::fromUTF8("macOS에서는 주 오디오 장치의 입력을 선택하세요."));
        return;
    }

    CoreAudioProcessTap tap;
    CoreAudioTapStartConfig config;
    config.deviceUid = requestedDeviceId;
    config.expectedSampleRate = requestedSampleRate;
    config.muteTappedProcesses = true;

    CoreAudioTapSessionCallbacks callbacks;
    callbacks.context = this;
    callbacks.onAudioBlock = [] (void* ctx,
                                 const float* const* channelData,
                                 const int* strides,
                                 int numChannels,
                                 int numFrames) noexcept
    {
        if (auto* self = static_cast<WasapiLoopbackCapture*> (ctx))
            self->pushExternalAudioBlock (channelData, numChannels, numFrames, false, nullptr, strides);
    };

    const auto startResult = tap.start (config, callbacks);
    if (! startResult.started || ! startResult.selfProcessExcluded)
    {
        setLastError (startResult.error.isNotEmpty()
                          ? startResult.error
                          : juce::String::fromUTF8("시스템 재생음 입력을 확인한 뒤 다시 연결하세요."));
        return;
    }

    {
        const juce::ScopedLock lock (diagnosticsLock);
        currentDeviceName = startResult.resolvedDeviceName;
    }

    runningSampleRate.store (startResult.sampleRate, std::memory_order_release);
    const auto capturedChannels = juce::jlimit (1, maximumCapturedChannels, startResult.channelCount);
    sourceChannelCount.store (capturedChannels, std::memory_order_release);
    lastKnownSourceChannelCount.store (capturedChannels, std::memory_order_release);
    selfProcessExcluded.store (startResult.selfProcessExcluded, std::memory_order_release);
    setCaptureRunning (true);

    while (! threadShouldExit())
    {
        wait (200);
        if (!threadShouldExit() && !tap.isRunning())
        {
            setCaptureRunning (false);
            recordMeasurementDiscontinuity();
            setLastError(juce::String::fromUTF8("시스템 재생음 연결이 바뀌었습니다. 장치와 48 kHz 설정을 확인하세요."));
            break;
        }
    }

    setCaptureRunning (false);
    tap.stop();
#else
    setLastError ("WASAPI input is only available on Windows.");
#endif
}

void WasapiLoopbackCapture::resetRing() noexcept
{
    recordMeasurementDiscontinuity();
    for (auto& channel : ring)
        std::fill (channel.begin(), channel.end(), 0.0f);

    writeFrameIndex.store (0, std::memory_order_release);
    maximumPlaybackPacketFrames.store (0, std::memory_order_release);
    latestPlaybackTargetLatencyMs.store (0.0, std::memory_order_release);
    nativeReadFrame.store (0, std::memory_order_release);
    packetPositionKnown = false;
    measurementValidFromFrame.store (0, std::memory_order_release);
    lastReadObservedWriteFrameIndex.store (0, std::memory_order_release);
    reprimeAfterWriteFrameIndex.store (0, std::memory_order_release);
    readPositionFrames = 0.0;
    lastReadRatio = 1.0;
    recoveryFadeSamples = 0;
    readNeedsReprime.store (true, std::memory_order_release);
    priming.store (true, std::memory_order_release);
    idle.store (false, std::memory_order_release);
}

void WasapiLoopbackCapture::requestReadReprime() noexcept
{
    recordMeasurementDiscontinuity();
    reprimeAfterWriteFrameIndex.store (writeFrameIndex.load (std::memory_order_acquire),
                                       std::memory_order_release);
    readNeedsReprime.store (true, std::memory_order_release);
}

void WasapiLoopbackCapture::recordMeasurementDiscontinuity() noexcept
{
    measurementReadReady.store (false, std::memory_order_release);
    measurementDiscontinuities.fetch_add (1, std::memory_order_acq_rel);
}

void WasapiLoopbackCapture::recordCaptureDiscontinuity() noexcept
{
    // The producer leads the consumer by the FIFO latency. A loss detected
    // before a sweep must not later pass through that sweep unnoticed merely
    // because its token was already included in the preflight baseline.
    measurementValidFromFrame.store (writeFrameIndex.load (std::memory_order_acquire),
                                     std::memory_order_release);
    recordMeasurementDiscontinuity();
}

void WasapiLoopbackCapture::recordUnderrun (int missingFrames) noexcept
{
    if (missingFrames <= 0)
        return;

    underrunFrameCount.fetch_add ((std::uint64_t) missingFrames, std::memory_order_acq_rel);
    underrunEventCount.fetch_add (1, std::memory_order_acq_rel);
}

void WasapiLoopbackCapture::writeFrame (const std::array<float, maximumCapturedChannels>& samples,
                                        int channelCount) noexcept
{
    const auto index = writeFrameIndex.load (std::memory_order_relaxed);
    const auto slot = (size_t) (index & ringMask);
    const auto channelsToWrite = juce::jlimit (0, maximumCapturedChannels, channelCount);
    for (int channel = 0; channel < channelsToWrite; ++channel)
        std::atomic_ref<float>(ring[(size_t) channel][slot]).store(samples[(size_t) channel], std::memory_order_release);
    writeFrameIndex.store (index + 1, std::memory_order_release);
    capturedFrameCount.fetch_add (1, std::memory_order_acq_rel);
}

void WasapiLoopbackCapture::pushExternalAudioBlock (const float* const* channelData,
                                                    int numChannels,
                                                    int numFrames,
                                                    bool interleaved,
                                                    const float* interleavedData,
                                                    const int* strides) noexcept
{
    if (numFrames <= 0 || numChannels <= 0)
        return;

    const auto capturedChannels = juce::jlimit (1, maximumCapturedChannels, numChannels);
    maximumPlaybackPacketFrames.store (std::max (maximumPlaybackPacketFrames.load (std::memory_order_relaxed),
                                                 static_cast<unsigned> (numFrames)),
                                       std::memory_order_release);

    for (int frame = 0; frame < numFrames; ++frame)
    {
        std::array<float, maximumCapturedChannels> samples {};
        if (interleaved)
        {
            if (interleavedData != nullptr)
            {
                const auto base = static_cast<size_t> (frame) * static_cast<size_t> (numChannels);
                for (int ch = 0; ch < capturedChannels; ++ch)
                    samples[static_cast<size_t> (ch)] = sanitiseInput (interleavedData[base + static_cast<size_t> (ch)]);
            }
        }
        else if (channelData != nullptr)
        {
            for (int ch = 0; ch < capturedChannels; ++ch)
            {
                const auto* ptr = channelData[ch];
                const int stride = strides != nullptr ? strides[ch] : 1;
                samples[static_cast<size_t> (ch)] = ptr != nullptr ? sanitiseInput (ptr[(size_t)frame * stride]) : 0.0f;
            }
        }

        const auto left = samples[0];
        const auto right = capturedChannels > 1 ? samples[1] : left;
        externalPeakLeft = juce::jmax (externalPeakLeft * 0.9995f, std::abs (left));
        externalPeakRight = juce::jmax (externalPeakRight * 0.9995f, std::abs (right));
        writeFrame (samples, capturedChannels);
    }

    latestPeakLeft.store (externalPeakLeft, std::memory_order_release);
    latestPeakRight.store (externalPeakRight, std::memory_order_release);
}

float WasapiLoopbackCapture::readInterpolatedSample (int channel, double position) noexcept
{
    const auto base = (std::int64_t) std::floor (position);
    const auto frac = (float) (position - (double) base);
    const auto slotA = (size_t) (((std::uint64_t) base) & ringMask);
    const auto slotB = (size_t) (((std::uint64_t) (base + 1)) & ringMask);
    static_assert(std::atomic_ref<float>::is_always_lock_free);
    static_assert(std::atomic_ref<float>::required_alignment <= alignof(float));
    const auto a = std::atomic_ref<float>(ring[(size_t) channel][slotA]).load(std::memory_order_acquire);
    const auto b = std::atomic_ref<float>(ring[(size_t) channel][slotB]).load(std::memory_order_acquire);
    return a + (b - a) * frac;
}

void WasapiLoopbackCapture::setLastError (const juce::String& error)
{
    const juce::ScopedLock lock (diagnosticsLock);
    lastErrorMessage = error;
}

juce::String WasapiLoopbackCapture::getLastError() const
{
    const juce::ScopedLock lock (diagnosticsLock);
    return lastErrorMessage;
}
} // namespace xtc
