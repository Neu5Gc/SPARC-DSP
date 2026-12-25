#pragma once

#include "JuceIncludes.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace xtc::head_tracking
{
struct OpenSeeFaceCameraDevice
{
    int index = -1;
    juce::String name;
};

struct OpenSeeFaceCameraListResult
{
    std::vector<OpenSeeFaceCameraDevice> devices;
    juce::String diagnosticOutput;
    juce::String error;
    bool timedOut = false;

    [[nodiscard]] bool succeeded() const noexcept { return error.isEmpty(); }
};

struct ManagedOpenSeeFaceProcessConfig
{
    juce::File executable;
    juce::File modelDirectory;
    int cameraIndex = 0;
    int targetPort = 0;
    int width = 640;
    int height = 360;
    int framesPerSecond = 30;
    int maximumThreads = 2;
    int model = 3;
};

struct ManagedOpenSeeFaceProcessSnapshot
{
    bool running = false;
    bool jobKillOnCloseActive = false;
    std::uint32_t processId = 0;
    std::optional<std::uint32_t> exitCode;
    juce::String lastError;
    // Last helper stdout/stderr bytes, retained as a bounded diagnostic tail.
    juce::String diagnosticTail;
};

/** Owns the packaged OpenSeeFace process and its Windows kill-on-close job. */
class ManagedOpenSeeFaceProcess
{
public:
    ManagedOpenSeeFaceProcess();
    virtual ~ManagedOpenSeeFaceProcess();

    static OpenSeeFaceCameraListResult listCameras (
        const juce::File& executable,
        int timeoutMs = 5000);

    static bool validateConfig (const ManagedOpenSeeFaceProcessConfig&,
                                juce::String& error);

    // Control-path methods: start()/stop() serialize their complete lifecycle
    // transactions. They may wait for bounded process teardown, so never call
    // them from the audio callback or a UI paint/layout path.
    // Virtual so tests can run the tracking chain without a camera or Windows.
    virtual bool start (const ManagedOpenSeeFaceProcessConfig&, juce::String& error);
    virtual bool stop (int timeoutMs, juce::String& error) noexcept;
    [[nodiscard]] virtual ManagedOpenSeeFaceProcessSnapshot snapshot() const;

private:
    struct Impl;
    bool stopUnderLifecycleLock (int timeoutMs, juce::String& error) noexcept;
    std::unique_ptr<Impl> impl;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ManagedOpenSeeFaceProcess)
};
} // namespace xtc::head_tracking
