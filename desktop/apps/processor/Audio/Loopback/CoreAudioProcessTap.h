// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "Audio/Loopback/WasapiLoopbackCapture.h"

#include <cstdint>
#include <vector>

namespace xtc
{
struct CoreAudioTapSessionCallbacks
{
    void* context = nullptr;
    void (*onAudioBlock) (void* context,
                          const float* const* channelData,
                          int numChannels,
                          int numFrames,
                          bool interleaved,
                          const float* interleavedData) noexcept = nullptr;
};

struct CoreAudioTapStartConfig
{
    juce::String deviceUid;
    double expectedSampleRate = 48000.0;
    bool muteTappedProcesses = true;
};

struct CoreAudioTapStartResult
{
    bool started = false;
    bool selfProcessExcluded = false;
    double sampleRate = 0.0;
    int channelCount = 0;
    juce::String resolvedDeviceName;
    juce::String error;
};

class CoreAudioProcessTap final
{
public:
    CoreAudioProcessTap();
    ~CoreAudioProcessTap();

    CoreAudioProcessTap (const CoreAudioProcessTap&) = delete;
    CoreAudioProcessTap& operator= (const CoreAudioProcessTap&) = delete;

    static bool isSupported() noexcept;
    static std::vector<LoopbackCaptureDevice> enumerateOutputDevices();

    CoreAudioTapStartResult start (const CoreAudioTapStartConfig& config,
                                   const CoreAudioTapSessionCallbacks& callbacks);
    void stop() noexcept;
    bool isRunning() const noexcept;

private:
    struct Impl;
    Impl* impl = nullptr;
};
} // namespace xtc
