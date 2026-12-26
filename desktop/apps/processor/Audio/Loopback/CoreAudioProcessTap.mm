// SPDX-License-Identifier: AGPL-3.0-only
#include "Audio/Loopback/CoreAudioProcessTap.h"

#if JUCE_MAC
#include "CoreAudioTapPolicy.h"
#include <chrono>
#include <memory>
#include <thread>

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
    if (AudioObjectGetPropertyDataSize (deviceId, &address, 0, nullptr, &dataSize) != noErr || dataSize < offsetof(AudioBufferList, mBuffers))
        return 0;

    std::vector<std::uint8_t> storage (dataSize, 0);
    auto* list = reinterpret_cast<AudioBufferList*> (storage.data());
    if (AudioObjectGetPropertyData (deviceId, &address, 0, nullptr, &dataSize, list) != noErr)
        return 0;

    if (dataSize < offsetof(AudioBufferList, mBuffers)
        || list->mNumberBuffers > (dataSize - offsetof(AudioBufferList, mBuffers)) / sizeof(AudioBuffer)) return 0;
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
        || listSize % sizeof (AudioObjectID) || listSize < sizeof (AudioObjectID))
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

template <typename T>
T property(AudioObjectID id, AudioObjectPropertySelector key)
{
    AudioObjectPropertyAddress address{key, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    T value{};
    UInt32 bytes = sizeof(value);
    return AudioObjectGetPropertyData(id, &address, 0, nullptr, &bytes, &value) == noErr && bytes == sizeof(value)
        ? value : T{};
}

std::vector<AudioStreamID> streams(AudioObjectID id, AudioObjectPropertyScope scope)
{
    AudioObjectPropertyAddress address{kAudioDevicePropertyStreams, scope, kAudioObjectPropertyElementMain};
    UInt32 bytes = 0;
    if (AudioObjectGetPropertyDataSize(id, &address, 0, nullptr, &bytes) != noErr
        || !bytes || bytes % sizeof(AudioStreamID) || bytes > 256 * sizeof(AudioStreamID)) return {};
    std::vector<AudioStreamID> ids(bytes / sizeof(AudioStreamID));
    if (AudioObjectGetPropertyData(id, &address, 0, nullptr, &bytes, ids.data()) != noErr
        || bytes != ids.size() * sizeof(AudioStreamID)) return {};
    return ids;
}

struct Delivery
{
    capture_tap::Gate gate;
    std::atomic<bool> invalid{false};
    CoreAudioTapSessionCallbacks callbacks;
    int width = 0;

    void deliver(const AudioBufferList* input) noexcept
    {
        if (!input || !input->mNumberBuffers || !gate.enter()) return;
        const auto block = capture_tap::map(*input, width);
        if (!block.frames) invalid.store(true, std::memory_order_release);
        else if (!invalid.load(std::memory_order_relaxed))
            callbacks.onAudioBlock(callbacks.context, block.data.data(), block.stride.data(), block.channels, block.frames);
        gate.leave();
    }
};
} // namespace

struct CoreAudioProcessTap::Impl final
{
    struct Tap { AudioObjectID id; UInt32 channels; };
    std::vector<Tap> taps;
    std::vector<AudioStreamID> sourceStreams, inputs;
    AudioObjectID source = kAudioObjectUnknown, aggregateDeviceId = kAudioObjectUnknown, self = kAudioObjectUnknown;
    AudioDeviceIOProcID ioProcId = nullptr;
    std::shared_ptr<Delivery> delivery;
    double rate = 0;
    juce::String sourceUid;

    int inputWidth() const
    {
        int total = 0;
        for (const auto stream : inputs)
        {
            const auto f = property<AudioStreamBasicDescription>(stream, kAudioStreamPropertyVirtualFormat);
            if (!capture_tap::accepted(f, rate)) return 0;
            total += (int) f.mChannelsPerFrame;
        }
        return total;
    }

    bool valid() const
    {
        if (!delivery || delivery->invalid.load(std::memory_order_acquire)) return false;
        const double selectedRate = source ? readNominalSampleRate(source) : 0.;
        const bool same = property<pid_t>(self, kAudioProcessPropertyPID) == getpid()
            && (!source || (getDeviceStringProperty(source, kAudioDevicePropertyDeviceUID) == sourceUid
                && streams(source, kAudioObjectPropertyScopeOutput) == sourceStreams));
        const bool alive = property<UInt32>(aggregateDeviceId, kAudioDevicePropertyDeviceIsAlive)
            && (!source || (selectedRate > 0 && property<UInt32>(source, kAudioDevicePropertyDeviceIsAlive)));
        int width = 0;
        for (const auto tap : taps)
        {
            const auto f = property<AudioStreamBasicDescription>(tap.id, kAudioTapPropertyFormat);
            if (!capture_tap::accepted(f, rate) || f.mChannelsPerFrame != tap.channels) return false;
            width += (int) f.mChannelsPerFrame;
        }
        const bool validFormat = width == delivery->width && inputWidth() == width
            && streams(aggregateDeviceId, kAudioObjectPropertyScopeInput) == inputs;
        // TapAutoStart holds the device until a tapped process plays, so a device that is not
        // running yet is normal silence and not a lost connection.
        return capture_tap::healthy({ioProcId != nullptr, alive, same, validFormat,
                                    readNominalSampleRate(aggregateDeviceId), rate, selectedRate});
    }

    void teardown() noexcept
    {
        if (delivery) delivery->gate.close();
        if (ioProcId)
        {
            AudioDeviceStop (aggregateDeviceId, ioProcId);
            AudioDeviceDestroyIOProcID (aggregateDeviceId, ioProcId);
            ioProcId = nullptr;
        }
        // HAL retains the block on failed unregister. Closed blocks own no usable client access.
        if (delivery)
        {
            while (!delivery->gate.drained()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            delivery.reset();
        }
        if (aggregateDeviceId != kAudioObjectUnknown)
        {
            AudioHardwareDestroyAggregateDevice (aggregateDeviceId);
            aggregateDeviceId = kAudioObjectUnknown;
        }
        if (@available (macOS 14.2, *))
            for (const auto tap : taps) AudioHardwareDestroyProcessTap (tap.id);
        taps.clear();
        inputs.clear();
        sourceStreams.clear();
        source = kAudioObjectUnknown;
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
        || dataSize % sizeof (AudioObjectID) || dataSize < sizeof (AudioObjectID))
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

    if (! isSupported() || !std::isfinite(config.expectedSampleRate)
        || config.expectedSampleRate <= 0 || !callbacks.onAudioBlock)
    {
        result.error = juce::String::fromUTF8("macOS 14.2 이상에서 48 kHz 출력 장치를 선택하세요.");
        return result;
    }

    @autoreleasepool
    {
        if (@available (macOS 14.2, *))
        {
            const auto fail = [&](const char* message, OSStatus status = noErr)
            {
                impl->teardown();
                result.error = juce::String::fromUTF8(message);
                if (status != noErr) result.error += " (" + osStatusToString(status) + ")";
                return result;
            };
            impl->self = resolveSelfProcessObjectId();
            const bool global = config.deviceUid.isEmpty();
            if (!global)
            {
                NSString* uid = [NSString stringWithUTF8String:config.deviceUid.toRawUTF8()];
                CFStringRef qualifier = (__bridge CFStringRef)uid;
                AudioObjectPropertyAddress key{kAudioHardwarePropertyTranslateUIDToDevice,
                    kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
                UInt32 bytes = sizeof(impl->source);
                if (!uid || config.deviceUid.startsWith(tapAggregateUidPrefix)
                    || AudioObjectGetPropertyData(kAudioObjectSystemObject, &key, sizeof(qualifier), &qualifier,
                                                   &bytes, &impl->source) != noErr || !impl->source)
                    return fail("선택한 재생 장치를 연결한 뒤 다시 시도하세요.");
                impl->sourceUid = config.deviceUid;
                impl->sourceStreams = streams(impl->source, kAudioObjectPropertyScopeOutput);
                if (impl->sourceStreams.empty()) return fail("선택한 재생 장치의 출력 채널을 확인하세요.");
                result.resolvedDeviceName = getDeviceStringProperty(impl->source, kAudioObjectPropertyName);
                if (result.resolvedDeviceName.isEmpty()) result.resolvedDeviceName = config.deviceUid;
            }
            else result.resolvedDeviceName = juce::String::fromUTF8("시스템 재생음 (Core Audio Tap)");

            const int count = capture_tap::tapCount(impl->self, global, (int)impl->sourceStreams.size());
            if (!count || property<pid_t>(impl->self, kAudioProcessPropertyPID) != getpid())
                return fail("자기 출력 제외를 확인할 수 없습니다. 출력 장치를 다시 연결하세요.");

            NSArray<NSNumber*>* excluded = @[ @(impl->self) ];
            NSString* name = [NSString stringWithUTF8String:tapAggregateName];
            NSMutableArray* list = [NSMutableArray array];
            impl->rate = config.expectedSampleRate;
            impl->taps.reserve((size_t)count);
            int width = 0;
            for (int i = 0; i < count && width < capture_tap::lanes; ++i)
            {
                CATapDescription* desc = global
                    ? [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:excluded]
                    : [[CATapDescription alloc] initExcludingProcesses:excluded
                                                          andDeviceUID:[NSString stringWithUTF8String:config.deviceUid.toRawUTF8()]
                                                            withStream:i];
                if (!desc || !desc.exclusive || ![desc.processes containsObject:@(impl->self)])
                    return fail("자기 출력 제외에 실패했습니다. 재생 장치를 다시 선택하세요.");
                desc.name = name;
                desc.privateTap = YES;
                desc.muteBehavior = config.muteTappedProcesses ? CATapMutedWhenTapped : CATapUnmuted;

                AudioObjectID tap = kAudioObjectUnknown;
                const auto error = AudioHardwareCreateProcessTap(desc, &tap);
                if (error != noErr || !tap)
                    return fail("시스템 재생음을 열 수 없습니다. 시스템 설정에서 오디오 녹음 권한과 장치를 확인하세요.", error);
                const auto f = property<AudioStreamBasicDescription>(tap, kAudioTapPropertyFormat);
                impl->taps.push_back({tap, f.mChannelsPerFrame});
                NSString* uid = desc.UUID.UUIDString;
                if (!uid.length) uid = [NSString stringWithUTF8String:getDeviceStringProperty(tap, kAudioTapPropertyUID).toRawUTF8()];
                if (!uid.length) return fail("시스템 재생음 탭을 식별할 수 없습니다. 다시 연결하세요.");
                [list addObject:@{ @(kAudioSubTapUIDKey):uid, @(kAudioSubTapDriftCompensationKey):@YES }];
                if (!f.mChannelsPerFrame || f.mChannelsPerFrame > 256)
                    return fail("재생 장치의 채널 구성을 확인하세요.");
                width += (int) f.mChannelsPerFrame;
            }

            NSString* aggregateUid = [NSString stringWithFormat:@"%s%@", tapAggregateUidPrefix, [[NSUUID UUID] UUIDString]];
            NSDictionary* aggregate = @{
                @(kAudioAggregateDeviceNameKey): name,
                @(kAudioAggregateDeviceUIDKey): aggregateUid,
                @(kAudioAggregateDeviceIsPrivateKey): @YES,
                @(kAudioAggregateDeviceIsStackedKey): @NO,
                @(kAudioAggregateDeviceTapAutoStartKey): @YES,
                @(kAudioAggregateDeviceTapListKey): list
            };
            AudioObjectID id = kAudioObjectUnknown;
            auto status = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)aggregate, &id);
            if (status != noErr || !id) return fail("시스템 재생음 장치를 만들 수 없습니다. 다시 연결하세요.", status);
            impl->aggregateDeviceId = id;
            if (std::abs(readNominalSampleRate(id) - impl->rate) >= 1.)
                trySetNominalSampleRate(id, impl->rate);
            impl->inputs = streams(id, kAudioObjectPropertyScopeInput);
            const auto delivery = std::make_shared<Delivery>();
            delivery->callbacks = callbacks;
            delivery->width = width;
            impl->delivery = delivery;
            if (!width || impl->inputWidth() != width)
                return fail("오디오 MIDI 설정에서 재생 장치의 형식과 48 kHz 설정을 확인하세요.");

            AudioDeviceIOProcID proc = nullptr;
            status = AudioDeviceCreateIOProcIDWithBlock(&proc, id, nullptr,
                ^(const AudioTimeStamp*, const AudioBufferList* data, const AudioTimeStamp*, AudioBufferList*, const AudioTimeStamp*)
                {
                    delivery->deliver(data);
                });
            if (status != noErr || !proc) return fail("시스템 재생음 입력을 등록할 수 없습니다. 다시 연결하세요.", status);
            impl->ioProcId = proc;
            if (!impl->valid()) return fail("재생 장치와 자기 출력 제외 상태를 확인하고 48 kHz로 다시 연결하세요.");
            status = AudioDeviceStart(id, proc);
            if (status != noErr)
                return fail("시스템 재생음 입력을 시작할 수 없습니다. 오디오 녹음 권한과 장치를 확인하세요.", status);
            result.started = result.selfProcessExcluded = true;
            result.sampleRate = impl->rate;
            result.channelCount = std::min(width, capture_tap::lanes);
        }
    }
    return result;
}

void CoreAudioProcessTap::stop() noexcept
{
    if (impl != nullptr)
        impl->teardown();
}

bool CoreAudioProcessTap::isRunning() const
{
    @autoreleasepool { return impl != nullptr && impl->valid(); }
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
bool CoreAudioProcessTap::isRunning() const { return false; }
} // namespace xtc

#endif
