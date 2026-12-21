// SPDX-License-Identifier: AGPL-3.0-only
#include "Audio/Loopback/CoreAudioProcessTap.h"

#if JUCE_MAC

#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/AudioHardware.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <unistd.h>

namespace xtc
{
namespace
{
constexpr auto tapAggregateName = "SPARC DSP System Tap";
constexpr auto tapAggregateUidPrefix = "com.sparc.dsp.tap.";

juce::String osStatusToString (OSStatus status)
{
    const auto code = static_cast<std::uint32_t> (status);
    char fourcc[5] = {
        static_cast<char> ((code >> 24) & 0xff),
        static_cast<char> ((code >> 16) & 0xff),
        static_cast<char> ((code >> 8) & 0xff),
        static_cast<char> (code & 0xff),
        '\0'
    };

    bool printable = true;
    for (int i = 0; i < 4; ++i)
    {
        if (fourcc[i] < 32 || fourcc[i] > 126)
        {
            printable = false;
            break;
        }
    }

    if (printable)
        return "OSStatus '" + juce::String (fourcc) + "' (" + juce::String (static_cast<int> (status)) + ")";

    return "OSStatus " + juce::String (static_cast<int> (status));
}

juce::String cfStringToJuce (CFStringRef ref)
{
    if (ref == nullptr)
        return {};

    @autoreleasepool
    {
        NSString* str = (__bridge NSString*) ref;
        const char* utf8 = [str UTF8String];
        return utf8 != nullptr ? juce::String::fromUTF8 (utf8) : juce::String {};
    }
}

juce::String getDeviceStringProperty (AudioObjectID objectId, AudioObjectPropertySelector selector)
{
    AudioObjectPropertyAddress address {
        selector,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    CFStringRef value = nullptr;
    UInt32 dataSize = sizeof (value);
    if (AudioObjectGetPropertyData (objectId, &address, 0, nullptr, &dataSize, &value) != noErr || value == nullptr)
        return {};

    auto result = cfStringToJuce (value);
    CFRelease (value);
    return result;
}

int getDeviceOutputChannelCount (AudioObjectID deviceId)
{
    AudioObjectPropertyAddress address {
        kAudioDevicePropertyStreamConfiguration,
        kAudioObjectPropertyScopeOutput,
        kAudioObjectPropertyElementMain
    };

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize (deviceId, &address, 0, nullptr, &dataSize) != noErr || dataSize == 0)
        return 0;

    std::vector<std::uint8_t> storage (dataSize, 0);
    auto* list = reinterpret_cast<AudioBufferList*> (storage.data());
    if (AudioObjectGetPropertyData (deviceId, &address, 0, nullptr, &dataSize, list) != noErr)
        return 0;

    int totalChannels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i)
        totalChannels += static_cast<int> (list->mBuffers[i].mNumberChannels);
    return totalChannels;
}

AudioObjectID getDefaultOutputDeviceId()
{
    AudioObjectPropertyAddress address {
        kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    AudioObjectID deviceId = kAudioObjectUnknown;
    UInt32 dataSize = sizeof (deviceId);
    if (AudioObjectGetPropertyData (kAudioObjectSystemObject, &address, 0, nullptr, &dataSize, &deviceId) != noErr)
        return kAudioObjectUnknown;

    return deviceId;
}

AudioObjectID resolveSelfProcessObjectId()
{
    pid_t selfPid = getpid();
    AudioObjectPropertyAddress translateAddr {
        kAudioHardwarePropertyTranslatePIDToProcessObject,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    AudioObjectID processObject = kAudioObjectUnknown;
    UInt32 dataSize = sizeof (processObject);
    if (AudioObjectGetPropertyData (kAudioObjectSystemObject,
                                    &translateAddr,
                                    sizeof (selfPid),
                                    &selfPid,
                                    &dataSize,
                                    &processObject) == noErr
        && processObject != kAudioObjectUnknown)
    {
        return processObject;
    }

    // Fallback: scan kAudioHardwarePropertyProcessObjectList by PID.
    AudioObjectPropertyAddress listAddr {
        kAudioHardwarePropertyProcessObjectList,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    UInt32 listSize = 0;
    if (AudioObjectGetPropertyDataSize (kAudioObjectSystemObject, &listAddr, 0, nullptr, &listSize) != noErr
        || listSize < sizeof (AudioObjectID))
        return kAudioObjectUnknown;

    std::vector<AudioObjectID> processes (listSize / sizeof (AudioObjectID), kAudioObjectUnknown);
    if (AudioObjectGetPropertyData (kAudioObjectSystemObject, &listAddr, 0, nullptr, &listSize, processes.data()) != noErr)
        return kAudioObjectUnknown;

    AudioObjectPropertyAddress pidAddr {
        kAudioProcessPropertyPID,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    for (const auto candidate : processes)
    {
        pid_t candidatePid = 0;
        UInt32 pidSize = sizeof (candidatePid);
        if (AudioObjectGetPropertyData (candidate, &pidAddr, 0, nullptr, &pidSize, &candidatePid) == noErr
            && candidatePid == selfPid)
        {
            return candidate;
        }
    }

    return kAudioObjectUnknown;
}

double readNominalSampleRate (AudioObjectID deviceId)
{
    AudioObjectPropertyAddress address {
        kAudioDevicePropertyNominalSampleRate,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    Float64 rate = 0.0;
    UInt32 dataSize = sizeof (rate);
    if (AudioObjectGetPropertyData (deviceId, &address, 0, nullptr, &dataSize, &rate) != noErr)
        return 0.0;

    return static_cast<double> (rate);
}

void trySetNominalSampleRate (AudioObjectID deviceId, double desiredRate)
{
    AudioObjectPropertyAddress address {
        kAudioDevicePropertyNominalSampleRate,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    Float64 rate = static_cast<Float64> (desiredRate);
    AudioObjectSetPropertyData (deviceId, &address, 0, nullptr, sizeof (rate), &rate);
}

bool readInputStreamFormat (AudioObjectID deviceId, AudioStreamBasicDescription& format)
{
    format = {};
    AudioObjectPropertyAddress address {
        kAudioDevicePropertyStreamFormat,
        kAudioObjectPropertyScopeInput,
        kAudioObjectPropertyElementMain
    };

    UInt32 dataSize = sizeof (format);
    return AudioObjectGetPropertyData (deviceId, &address, 0, nullptr, &dataSize, &format) == noErr;
}

bool readTapFormat (AudioObjectID tapId, AudioStreamBasicDescription& format)
{
    format = {};
    AudioObjectPropertyAddress address {
        kAudioTapPropertyFormat,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    UInt32 dataSize = sizeof (format);
    return AudioObjectGetPropertyData (tapId, &address, 0, nullptr, &dataSize, &format) == noErr;
}

bool isSampleRateClose (double a, double b) noexcept
{
    return std::abs (a - b) < 1.0;
}
} // namespace

struct CoreAudioProcessTap::Impl final
{
    AudioObjectID tapId = kAudioObjectUnknown;
    AudioObjectID aggregateDeviceId = kAudioObjectUnknown;
    AudioDeviceIOProcID ioProcId = nullptr;
    AudioStreamBasicDescription streamFormat {};
    CoreAudioTapSessionCallbacks callbacks {};
    std::atomic<bool> active { false };

    static OSStatus ioProc (AudioObjectID /*inDevice*/,
                            const AudioTimeStamp* /*inNow*/,
                            const AudioBufferList* inInputData,
                            const AudioTimeStamp* /*inInputTime*/,
                            AudioBufferList* /*outOutputData*/,
                            const AudioTimeStamp* /*inOutputTime*/,
                            void* inClientData) noexcept
    {
        auto* self = static_cast<Impl*> (inClientData);
        if (self == nullptr || ! self->active.load (std::memory_order_acquire)
            || inInputData == nullptr || self->callbacks.onAudioBlock == nullptr)
            return noErr;

        if (inInputData->mNumberBuffers == 0)
            return noErr;

        const bool isFloat = (self->streamFormat.mFormatID == kAudioFormatLinearPCM)
                          && ((self->streamFormat.mFormatFlags & kAudioFormatFlagIsFloat) != 0)
                          && (self->streamFormat.mBitsPerChannel == 32);
        if (! isFloat)
            return noErr;

        const bool isNonInterleaved = (self->streamFormat.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0
                                   || (inInputData->mNumberBuffers > 1 && inInputData->mBuffers[0].mNumberChannels == 1);

        if (isNonInterleaved)
        {
            std::array<const float*, WasapiLoopbackCapture::maximumCapturedChannels> pointers {};
            const int numChannels = juce::jmin (static_cast<int> (inInputData->mNumberBuffers),
                                                WasapiLoopbackCapture::maximumCapturedChannels);
            if (numChannels <= 0)
                return noErr;

            int numFrames = 0;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                const auto& buf = inInputData->mBuffers[static_cast<UInt32> (ch)];
                pointers[static_cast<size_t> (ch)] = static_cast<const float*> (buf.mData);
                const int bufFrames = static_cast<int> (buf.mDataByteSize / sizeof (float));
                numFrames = ch == 0 ? bufFrames : juce::jmin (numFrames, bufFrames);
            }

            if (numFrames > 0)
                self->callbacks.onAudioBlock (self->callbacks.context,
                                              pointers.data(),
                                              numChannels,
                                              numFrames,
                                              false,
                                              nullptr);
        }
        else
        {
            const auto& buf = inInputData->mBuffers[0];
            const int numChannels = juce::jmin (static_cast<int> (buf.mNumberChannels),
                                                WasapiLoopbackCapture::maximumCapturedChannels);
            if (numChannels <= 0 || buf.mData == nullptr)
                return noErr;

            const int bytesPerFrame = static_cast<int> (buf.mNumberChannels * sizeof (float));
            const int numFrames = bytesPerFrame > 0 ? static_cast<int> (buf.mDataByteSize / static_cast<UInt32> (bytesPerFrame)) : 0;
            if (numFrames > 0)
                self->callbacks.onAudioBlock (self->callbacks.context,
                                              nullptr,
                                              static_cast<int> (buf.mNumberChannels),
                                              numFrames,
                                              true,
                                              static_cast<const float*> (buf.mData));
        }

        return noErr;
    }

    void teardown() noexcept
    {
        active.store (false, std::memory_order_release);

        if (aggregateDeviceId != kAudioObjectUnknown && ioProcId != nullptr)
        {
            AudioDeviceStop (aggregateDeviceId, ioProcId);
            AudioDeviceDestroyIOProcID (aggregateDeviceId, ioProcId);
            ioProcId = nullptr;
        }

        if (aggregateDeviceId != kAudioObjectUnknown)
        {
            AudioHardwareDestroyAggregateDevice (aggregateDeviceId);
            aggregateDeviceId = kAudioObjectUnknown;
        }

        if (tapId != kAudioObjectUnknown)
        {
            if (@available (macOS 14.2, *))
                AudioHardwareDestroyProcessTap (tapId);
            tapId = kAudioObjectUnknown;
        }
    }
};

CoreAudioProcessTap::CoreAudioProcessTap()
    : impl (new Impl())
{
}

CoreAudioProcessTap::~CoreAudioProcessTap()
{
    stop();
    delete impl;
    impl = nullptr;
}

bool CoreAudioProcessTap::isSupported() noexcept
{
    if (@available (macOS 14.2, *))
        return true;
    return false;
}

std::vector<LoopbackCaptureDevice> CoreAudioProcessTap::enumerateOutputDevices()
{
    std::vector<LoopbackCaptureDevice> devices;
    if (! isSupported())
        return devices;

    AudioObjectPropertyAddress address {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize (kAudioObjectSystemObject, &address, 0, nullptr, &dataSize) != noErr
        || dataSize < sizeof (AudioObjectID))
        return devices;

    std::vector<AudioObjectID> ids (dataSize / sizeof (AudioObjectID), kAudioObjectUnknown);
    if (AudioObjectGetPropertyData (kAudioObjectSystemObject, &address, 0, nullptr, &dataSize, ids.data()) != noErr)
        return devices;

    const auto defaultOutputId = getDefaultOutputDeviceId();

    for (const auto deviceId : ids)
    {
        if (deviceId == kAudioObjectUnknown)
            continue;

        if (getDeviceOutputChannelCount (deviceId) <= 0)
            continue;

        const auto uid = getDeviceStringProperty (deviceId, kAudioDevicePropertyDeviceUID);
        if (uid.isEmpty() || uid.startsWith (tapAggregateUidPrefix))
            continue;

        auto name = getDeviceStringProperty (deviceId, kAudioObjectPropertyName);
        if (name.isEmpty())
            name = uid;

        LoopbackCaptureDevice entry;
        entry.id = uid;
        entry.name = name;
        entry.isDefault = (deviceId == defaultOutputId);
        devices.push_back (std::move (entry));
    }

    return devices;
}

CoreAudioTapStartResult CoreAudioProcessTap::start (const CoreAudioTapStartConfig& config,
                                                    const CoreAudioTapSessionCallbacks& callbacks)
{
    CoreAudioTapStartResult result;
    stop();

    if (! isSupported())
    {
        result.error = "Core Audio Process Tap requires macOS 14.2 or newer.";
        return result;
    }

    if (config.expectedSampleRate <= 0.0)
    {
        result.error = "macOS system audio loopback requires a valid output sample rate.";
        return result;
    }

    @autoreleasepool
    {
        if (@available (macOS 14.2, *))
        {
            const auto selfProcessId = resolveSelfProcessObjectId();
            NSMutableArray<NSNumber*>* excludedProcesses = [NSMutableArray array];
            if (selfProcessId != kAudioObjectUnknown)
            {
                [excludedProcesses addObject:@(selfProcessId)];
                result.selfProcessExcluded = true;
            }

            CATapDescription* tapDesc = nil;
            if (config.deviceUid.isNotEmpty())
            {
                NSString* nsUid = [NSString stringWithUTF8String:config.deviceUid.toRawUTF8()];
                tapDesc = [[CATapDescription alloc] initExcludingProcesses:excludedProcesses
                                                              andDeviceUID:nsUid
                                                                withStream:0];
                result.resolvedDeviceName = config.deviceUid;
                for (const auto& dev : enumerateOutputDevices())
                {
                    if (dev.id == config.deviceUid)
                    {
                        result.resolvedDeviceName = dev.name;
                        break;
                    }
                }
            }
            else
            {
                tapDesc = [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:excludedProcesses];
                result.resolvedDeviceName = juce::String::fromUTF8 ("macOS 시스템 오디오 (SPARC 제외)");
            }

            if (tapDesc == nil)
            {
                result.error = "Could not allocate Core Audio tap description.";
                return result;
            }

            NSString* tapName = [NSString stringWithUTF8String:tapAggregateName] ?: @"SPARC DSP System Tap";
            tapDesc.name = tapName;
            tapDesc.privateTap = YES;
            tapDesc.muteBehavior = config.muteTappedProcesses ? CATapMutedWhenTapped : CATapUnmuted;

            AudioObjectID tapId = kAudioObjectUnknown;
            OSStatus status = AudioHardwareCreateProcessTap (tapDesc, &tapId);
            if (status != noErr || tapId == kAudioObjectUnknown)
            {
                result.error = "Could not create Core Audio process tap (" + osStatusToString (status)
                             + "). Check System Settings > Privacy & Security > System Audio Recording Only.";
                return result;
            }
            impl->tapId = tapId;

            NSString* tapUid = tapDesc.UUID.UUIDString;
            if (tapUid == nil || tapUid.length == 0)
            {
                const auto queriedUid = getDeviceStringProperty (tapId, kAudioTapPropertyUID);
                if (queriedUid.isNotEmpty())
                    tapUid = [NSString stringWithUTF8String:queriedUid.toRawUTF8()];
            }

            if (tapUid == nil || tapUid.length == 0)
            {
                impl->teardown();
                result.error = "Could not read Core Audio process tap UID.";
                return result;
            }

            NSString* aggUid = [NSString stringWithFormat:@"%s%@", tapAggregateUidPrefix, [[NSUUID UUID] UUIDString]];
            NSDictionary* subTapDict = @{
                @(kAudioSubTapUIDKey): tapUid,
                @(kAudioSubTapDriftCompensationKey): @YES
            };
            NSDictionary* aggDesc = @{
                @(kAudioAggregateDeviceNameKey): tapName,
                @(kAudioAggregateDeviceUIDKey): aggUid,
                @(kAudioAggregateDeviceIsPrivateKey): @YES,
                @(kAudioAggregateDeviceIsStackedKey): @NO,
                @(kAudioAggregateDeviceTapAutoStartKey): @YES,
                @(kAudioAggregateDeviceTapListKey): @[ subTapDict ]
            };

            AudioObjectID aggId = kAudioObjectUnknown;
            status = AudioHardwareCreateAggregateDevice ((__bridge CFDictionaryRef) aggDesc, &aggId);
            if (status != noErr || aggId == kAudioObjectUnknown)
            {
                impl->teardown();
                result.error = "Could not create Core Audio tap aggregate device (" + osStatusToString (status) + ").";
                return result;
            }
            impl->aggregateDeviceId = aggId;

            auto actualRate = readNominalSampleRate (aggId);
            if (actualRate <= 0.0)
            {
                AudioStreamBasicDescription tapFormat {};
                if (readTapFormat (tapId, tapFormat))
                    actualRate = tapFormat.mSampleRate;
            }

            if (actualRate > 0.0 && ! isSampleRateClose (actualRate, config.expectedSampleRate))
            {
                trySetNominalSampleRate (aggId, config.expectedSampleRate);
                const auto updatedRate = readNominalSampleRate (aggId);
                if (updatedRate > 0.0)
                    actualRate = updatedRate;
            }

            if (actualRate <= 0.0 || ! isSampleRateClose (actualRate, config.expectedSampleRate))
            {
                impl->teardown();
                result.error = "macOS system audio tap is " + juce::String (actualRate, 0)
                             + " Hz but SPARC output is " + juce::String (config.expectedSampleRate, 0)
                             + " Hz. Set the output device sample rate in Audio MIDI Setup to "
                             + juce::String (config.expectedSampleRate, 0) + " Hz.";
                return result;
            }

            AudioStreamBasicDescription inputFormat {};
            if (! readInputStreamFormat (aggId, inputFormat) || inputFormat.mChannelsPerFrame == 0)
            {
                if (! readTapFormat (tapId, inputFormat) || inputFormat.mChannelsPerFrame == 0)
                {
                    impl->teardown();
                    result.error = "Core Audio tap aggregate device exposes no input channels.";
                    return result;
                }
            }

            impl->streamFormat = inputFormat;
            impl->callbacks = callbacks;

            AudioDeviceIOProcID ioProcId = nullptr;
            status = AudioDeviceCreateIOProcID (aggId, &Impl::ioProc, impl, &ioProcId);
            if (status != noErr || ioProcId == nullptr)
            {
                impl->teardown();
                result.error = "Could not register Core Audio tap IOProc (" + osStatusToString (status) + ").";
                return result;
            }
            impl->ioProcId = ioProcId;
            impl->active.store (true, std::memory_order_release);

            status = AudioDeviceStart (aggId, ioProcId);
            if (status != noErr)
            {
                impl->teardown();
                result.error = "Could not start Core Audio tap stream (" + osStatusToString (status) + ").";
                return result;
            }

            result.started = true;
            result.sampleRate = actualRate;
            result.channelCount = juce::jlimit (1,
                                                WasapiLoopbackCapture::maximumCapturedChannels,
                                                static_cast<int> (inputFormat.mChannelsPerFrame));
        }
    }

    return result;
}

void CoreAudioProcessTap::stop() noexcept
{
    if (impl != nullptr)
        impl->teardown();
}

bool CoreAudioProcessTap::isRunning() const noexcept
{
    return impl != nullptr && impl->active.load (std::memory_order_acquire);
}
} // namespace xtc

#else

namespace xtc
{
struct CoreAudioProcessTap::Impl final {};
CoreAudioProcessTap::CoreAudioProcessTap() = default;
CoreAudioProcessTap::~CoreAudioProcessTap() = default;
bool CoreAudioProcessTap::isSupported() noexcept { return false; }
std::vector<LoopbackCaptureDevice> CoreAudioProcessTap::enumerateOutputDevices() { return {}; }
CoreAudioTapStartResult CoreAudioProcessTap::start (const CoreAudioTapStartConfig&, const CoreAudioTapSessionCallbacks&)
{
    CoreAudioTapStartResult result;
    result.error = "Core Audio Process Tap is only available on macOS.";
    return result;
}
void CoreAudioProcessTap::stop() noexcept {}
bool CoreAudioProcessTap::isRunning() const noexcept { return false; }
} // namespace xtc

#endif
