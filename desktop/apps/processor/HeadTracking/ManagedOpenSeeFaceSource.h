#pragma once

#include "HeadTracking/ManagedOpenSeeFaceProcess.h"
#include "HeadTracking/OpenSeeFaceUdpReceiver.h"

namespace xtc::head_tracking
{
struct ManagedOpenSeeFaceSourceConfig
{
    juce::File executable;
    juce::File modelDirectory;
    int cameraIndex = 0;
    int width = 640;
    int height = 360;
    int framesPerSecond = 30;
    int maximumThreads = 2;
    int model = 3;
    // How long start() watches a new helper for an early failure or a first pose.
    int readinessTimeoutMs = 10000;
};

struct OpenSeeFaceInstallation
{
    juce::File executable;
    juce::File modelDirectory;
};

struct ManagedOpenSeeFaceSourceSnapshot
{
    ManagedOpenSeeFaceSourceConfig config;
    OpenSeeFaceUdpReceiverSnapshot receiver;
    ManagedOpenSeeFaceProcessSnapshot process;
    bool requested = false;
    juce::String lastError;
};

/** Combines an ephemeral loopback receiver with the managed tracker process. */
class ManagedOpenSeeFaceSource final
{
public:
    explicit ManagedOpenSeeFaceSource (std::unique_ptr<ManagedOpenSeeFaceProcess> = nullptr);
    ~ManagedOpenSeeFaceSource();

    static OpenSeeFaceCameraListResult listCameras (
        const juce::File& executable,
        int timeoutMs = 5000);

    /** Resolve empty overrides against the private packaged helper layout. */
    static OpenSeeFaceInstallation resolveInstallation (
        const juce::File& executableOverride = {},
        const juce::File& modelDirectoryOverride = {});

    /** Blocking control-worker operation. Success means that the helper runs and the
        receiver listens. A face may appear later; snapshot() has no pose until then. */
    bool start (const ManagedOpenSeeFaceSourceConfig&, juce::String& error);
    void stop() noexcept;
    [[nodiscard]] ManagedOpenSeeFaceSourceSnapshot snapshot() const;

private:
    mutable juce::CriticalSection stateLock;
    ManagedOpenSeeFaceSourceConfig currentConfig;
    bool requested = false;
    juce::String lastError;
    OpenSeeFaceUdpReceiver receiver;
    std::unique_ptr<ManagedOpenSeeFaceProcess> process;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ManagedOpenSeeFaceSource)
};
} // namespace xtc::head_tracking
