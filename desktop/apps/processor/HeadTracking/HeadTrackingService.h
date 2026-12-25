#pragma once

#include "HeadTracking/ManagedOpenSeeFaceSource.h"
#include "HeadTracking/OpenTrackUdpReceiver.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace xtc::head_tracking
{
enum class HeadTrackingInputSource
{
    openTrackUdp,
    managedWebcam
};

enum class WebcamTrackingQuality
{
    performance,
    balanced,
    accuracy
};

enum class ManagedWebcamSelectionPolicy
{
    savedName,
    // One current UI choice: re-enumerate and require both index and name.
    explicitIndexAndName
};

/** The input this system can use. The bundled webcam tracker is a Windows program. */
[[nodiscard]] constexpr HeadTrackingInputSource platformHeadTrackingInputSource() noexcept
{
#if JUCE_WINDOWS
    return HeadTrackingInputSource::managedWebcam;
#else
    return HeadTrackingInputSource::openTrackUdp;
#endif
}

[[nodiscard]] juce::String headTrackingInputSourceToStableId (HeadTrackingInputSource);
[[nodiscard]] std::optional<HeadTrackingInputSource> headTrackingInputSourceFromStableId (
    const juce::String&);
[[nodiscard]] juce::String webcamTrackingQualityToStableId (WebcamTrackingQuality);
[[nodiscard]] std::optional<WebcamTrackingQuality> webcamTrackingQualityFromStableId (
    const juce::String&);

struct ManagedWebcamConfig
{
    int cameraIndex = -1;
    juce::String cameraName;
    // Empty selects the private helper bundled beside SPARC DSP.
    juce::String helperExecutableOverride;
    int requestedFramesPerSecond = 30;
    WebcamTrackingQuality quality = WebcamTrackingQuality::balanced;
    // Runtime-only resolution metadata; ambiguous saved names cannot reconnect
    // automatically. Keep two explicitly selected same-name cameras distinct.
    bool cameraNameIsAmbiguous = false;
};

struct HeadTrackingConfig
{
    bool enabled = false;
    // Port zero is accepted for diagnostics/tests and asks the OS to select a
    // loopback port. Persisted user configuration uses ports 1..65535.
    int openTrackPort = 4242;
    double staleTimeoutSeconds = 0.25;
    HeadTrackingInputSource inputSource = HeadTrackingInputSource::openTrackUdp;
    ManagedWebcamConfig managedWebcam;
};

/** Compares the resolved physical camera identity. A valid index is stronger
    than a display name because Windows may expose multiple same-name cameras. */
[[nodiscard]] bool managedWebcamSelectionsReferToSamePhysicalCamera (
    const ManagedWebcamConfig&, const ManagedWebcamConfig&) noexcept;

using HeadTrackingConfigRequestToken = std::uint64_t;

enum class HeadTrackingConfigApplyStatus
{
    applied,
    rejected,
    superseded
};

struct HeadTrackingConfigApplyResult
{
    HeadTrackingConfigApplyStatus status = HeadTrackingConfigApplyStatus::rejected;
    HeadTrackingConfig resolvedConfig;
    juce::String error;

    [[nodiscard]] bool succeeded() const noexcept
    {
        return status == HeadTrackingConfigApplyStatus::applied;
    }
};

enum class HeadTrackingRuntimeState
{
    disabled,
    listening,
    tracking,
    stale,
    error
};

struct HeadTrackingSourceSnapshot
{
    HeadTrackingInputSource source = HeadTrackingInputSource::openTrackUdp;
    bool active = false;
    bool receiverListening = false;
    bool helperRunning = false;
    int boundLoopbackPort = 0;
    std::optional<PoseSample> latestPose;
    std::uint64_t acceptedSamples = 0;
    std::uint64_t rejectedSamples = 0;
    juce::String backendName;
    juce::String deviceName;
    std::optional<OpenSeeFaceFrame> webcamFrame;
    std::optional<double> rawLandmarkScore;
    std::optional<double> fitError;
    std::optional<std::uint32_t> processId;
    std::optional<std::uint32_t> exitCode;
    juce::String lastError;
};

struct HeadTrackingCameraDevice
{
    int index = -1;
    juce::String name;
};

struct HeadTrackingCameraListResult
{
    std::vector<HeadTrackingCameraDevice> devices;
    juce::String diagnosticOutput;
    juce::String error;
    bool timedOut = false;

    [[nodiscard]] bool succeeded() const noexcept { return error.isEmpty(); }
};

struct ManagedWebcamCameraResolutionResult
{
    ManagedWebcamConfig config;
    juce::String error;
    [[nodiscard]] bool succeeded() const noexcept { return error.isEmpty(); }
};

struct HeadTrackingRuntimeSnapshot
{
    HeadTrackingConfig config;
    HeadTrackingRuntimeState state = HeadTrackingRuntimeState::disabled;
    HeadTrackingSourceSnapshot source;
    FreshnessResult freshness;
    std::optional<Pose6D> relativePose;
    std::optional<PoseSample> referenceSample; // Same reference used by Recenter/Restore and raw anchors.
    std::optional<LateralCoordinate> relativeLateralCoordinate;
    double sampleAgeSeconds = 0.0;
    bool hasReferencePose = false;
    bool canRestoreReference = false;
    std::uint64_t referenceGeneration = 0;
    juce::String statusMessage;
};

/** Stable compatibility key for measured lateral BRIR bundles. It deliberately
    excludes transient pose/quality data while retaining the selected adapter,
    endpoint/device, and lateral-coordinate convention. */
[[nodiscard]] juce::String headTrackingSourceIdentity (
    const HeadTrackingRuntimeSnapshot&);

// Control-worker service. The receiver owns its network thread; this facade
// publishes immutable snapshots and never participates in audio callbacks.
class HeadTrackingService final
{
public:
    HeadTrackingService() = default;

    /** Reserve on the requesting thread before queueing a configuration job.
        This is bounded atomic work; the resulting token preserves request order
        across the independent startup and Preferences worker pools. */
    [[nodiscard]] HeadTrackingConfigRequestToken reserveConfigRequest() noexcept;

    /** Shows a queued start-up configuration in snapshot() until a request has
        finished, so the saved input does not look switched off meanwhile. */
    void announceStartup (HeadTrackingConfig queued)
    {
        const juce::ScopedLock lock (stateLock);
        announcedStartup = std::move (queued);
    }

    /** Worker-only lifecycle operation. Rejects superseded tokens after taking
        the lifecycle lock and captures resolvedConfig before releasing it. */
    [[nodiscard]] HeadTrackingConfigApplyResult applyConfigRequest (
        HeadTrackingConfigRequestToken, HeadTrackingConfig desired,
        ManagedWebcamSelectionPolicy = ManagedWebcamSelectionPolicy::savedName);

    /** Blocking lifecycle operation for a worker/control thread only. Never call
        from the message thread or an audio callback. Calls are serialized. This
        synchronous convenience overload reserves its request immediately. */
    bool applyConfig (HeadTrackingConfig desired, juce::String& error,
                      ManagedWebcamSelectionPolicy = ManagedWebcamSelectionPolicy::savedName);
    [[nodiscard]] HeadTrackingConfig config() const;
    [[nodiscard]] HeadTrackingRuntimeSnapshot snapshot() const;

    /** Blocking helper discovery for Preferences workers only. Never call this
        from the message thread or an audio callback. */
    [[nodiscard]] static HeadTrackingCameraListResult listManagedWebcamCameras (
        const juce::String& helperExecutableOverride,
        int timeoutMs = 5000);

    /** Pure name-first camera resolution, exposed for focused regression tests. */
    [[nodiscard]] static ManagedWebcamCameraResolutionResult resolveManagedWebcamCamera (
        const ManagedWebcamConfig&, const HeadTrackingCameraListResult&,
        ManagedWebcamSelectionPolicy = ManagedWebcamSelectionPolicy::savedName);

    /** Worker-only explicit restart of the current input; request ordering is preserved. */
    [[nodiscard]] HeadTrackingConfigApplyResult restartInputRequest (HeadTrackingConfigRequestToken);

    bool recenter (juce::String& error);
    bool restorePreviousReference (juce::String& error);
    void clearReference();

private:
    friend struct HeadTrackingServiceTestAccess;
    HeadTrackingConfigApplyResult applyConfigRequestImpl (
        HeadTrackingConfigRequestToken, HeadTrackingConfig,
        ManagedWebcamSelectionPolicy, bool forceRestart);
    bool applyConfigUnderLifecycleLock (HeadTrackingConfigRequestToken,
                                        HeadTrackingConfig desired,
                                        juce::String& error,
                                        ManagedWebcamSelectionPolicy,
                                        bool& requestWasSuperseded, bool forceRestart);
    [[nodiscard]] bool commitConfigRequestIfLatest (
        HeadTrackingConfigRequestToken) noexcept;
    [[nodiscard]] static bool isValidConfig (const HeadTrackingConfig&) noexcept;
    [[nodiscard]] static Pose6D makeRelativePose (const Pose6D& pose,
                                                  const Pose6D& reference) noexcept;

    mutable juce::CriticalSection stateLock;
    juce::CriticalSection lifecycleLock;
    // reserveConfigRequest takes only this short lock. Lifecycle operations
    // take lifecycleLock first, then this lock only at their first irreversible
    // cutover, so the message thread never waits for camera enumeration/start.
    juce::CriticalSection requestOrderLock;
    std::atomic<HeadTrackingConfigRequestToken> latestConfigRequest { 0 };
    HeadTrackingConfig currentConfig;
    std::optional<PoseSample> referenceSample;
    // One-step center undo; invalidated at source lifecycle cutovers.
    std::optional<PoseSample> previousReferenceSample;
    std::uint64_t referenceGeneration = 0;
    OpenTrackUdpReceiver receiver;
    // Protected by stateLock; pairs published config/reference with the UDP
    // session, whose replacement is prepared outside that short lock.
    std::uint64_t committedUdpSessionGeneration = 0;
    std::unique_ptr<ManagedOpenSeeFaceSource> managedWebcamSource;
    juce::String lastConfigurationError;
    std::optional<HeadTrackingConfig> announcedStartup;

    // Tests replace these to run without a camera or the Windows helper.
    struct WebcamBackend
    {
        std::function<HeadTrackingCameraListResult (const juce::String&)> listCameras;
        std::function<std::unique_ptr<ManagedOpenSeeFaceProcess>()> createHelper;
        int startupTimeoutMs = 10000;
    } webcamBackend;
    [[nodiscard]] std::unique_ptr<ManagedOpenSeeFaceSource> createWebcamSource() const;
};
} // namespace xtc::head_tracking
