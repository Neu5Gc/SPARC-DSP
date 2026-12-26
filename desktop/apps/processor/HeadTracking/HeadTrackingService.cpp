#include "Persistence/UxLabProfile.h"
#include "HeadTrackingService.h"

#include "HeadTracking/YawCellSelector.h"

#include <algorithm>
#include <cmath>

namespace xtc::head_tracking
{
namespace
{
constexpr double minimumStaleTimeoutSeconds = 0.05;
constexpr double maximumStaleTimeoutSeconds = 5.0;
constexpr int maximumManagedWebcamIndex = 4096;
constexpr int maximumManagedWebcamFramesPerSecond = 240;

bool isValidInputSource (HeadTrackingInputSource source) noexcept
{
    switch (source)
    {
        case HeadTrackingInputSource::openTrackUdp:
        case HeadTrackingInputSource::managedWebcam:
            return true;
    }

    return false;
}

bool isValidWebcamQuality (WebcamTrackingQuality quality) noexcept
{
    switch (quality)
    {
        case WebcamTrackingQuality::performance:
        case WebcamTrackingQuality::balanced:
        case WebcamTrackingQuality::accuracy:
            return true;
    }

    return false;
}

bool sameManagedWebcamRuntimeConfig (const ManagedWebcamConfig& first,
                                     const ManagedWebcamConfig& second) noexcept
{
    return first.cameraIndex == second.cameraIndex
        && first.cameraName.trim().equalsIgnoreCase (second.cameraName.trim())
        && first.helperExecutableOverride == second.helperExecutableOverride
        && first.requestedFramesPerSecond == second.requestedFramesPerSecond
        && first.quality == second.quality;
}

ManagedOpenSeeFaceSourceConfig makeManagedSourceConfig (const ManagedWebcamConfig& config,
                                                       int startupTimeoutMs)
{
    ManagedOpenSeeFaceSourceConfig result;
    result.readinessTimeoutMs = startupTimeoutMs;
    if (config.helperExecutableOverride.trim().isNotEmpty())
    {
        result.executable = juce::File (config.helperExecutableOverride.trim());
        // A helper override names the conventional OpenSeeFace
        // Binary/facetracker.exe location; keep its sibling models directory
        // paired with that installation instead of mixing in packaged models.
        result.modelDirectory = result.executable.getParentDirectory()
                                    .getParentDirectory()
                                    .getChildFile ("models");
    }

    result.cameraIndex = config.cameraIndex;
    result.framesPerSecond = config.requestedFramesPerSecond;

    switch (config.quality)
    {
        case WebcamTrackingQuality::performance:
            result.width = 640;
            result.height = 360;
            result.model = 0;
            result.maximumThreads = 1;
            break;
        case WebcamTrackingQuality::balanced:
            result.width = 640;
            result.height = 360;
            result.model = 2;
            result.maximumThreads = 2;
            break;
        case WebcamTrackingQuality::accuracy:
            result.width = 1280;
            result.height = 720;
            result.model = 3;
            result.maximumThreads = 2;
            break;
    }

    return result;
}

double currentMonotonicSeconds() noexcept
{
    return juce::Time::getMillisecondCounterHiRes() * 0.001;
}

bool currentWorkerShouldExit() noexcept
{
    if (auto* job = juce::ThreadPoolJob::getCurrentThreadPoolJob())
        return job->shouldExit();
    return false;
}
} // namespace

bool managedWebcamSelectionsReferToSamePhysicalCamera (
    const ManagedWebcamConfig& first,
    const ManagedWebcamConfig& second) noexcept
{
    if (first.cameraIndex >= 0 && second.cameraIndex >= 0)
        return first.cameraIndex == second.cameraIndex;

    const auto firstName = first.cameraName.trim();
    const auto secondName = second.cameraName.trim();
    return firstName.isNotEmpty() && secondName.isNotEmpty()
        && firstName.equalsIgnoreCase (secondName);
}

juce::String headTrackingInputSourceToStableId (HeadTrackingInputSource source)
{
    switch (source)
    {
        case HeadTrackingInputSource::openTrackUdp: return "opentrack-udp";
        case HeadTrackingInputSource::managedWebcam: return "managed-webcam";
    }

    jassertfalse;
    return "opentrack-udp";
}

std::optional<HeadTrackingInputSource> headTrackingInputSourceFromStableId (
    const juce::String& value)
{
    const auto normalised = value.trim().toLowerCase();
    if (normalised == "opentrack-udp")
        return HeadTrackingInputSource::openTrackUdp;
    if (normalised == "managed-webcam")
        return HeadTrackingInputSource::managedWebcam;
    return std::nullopt;
}

juce::String webcamTrackingQualityToStableId (WebcamTrackingQuality quality)
{
    switch (quality)
    {
        case WebcamTrackingQuality::performance: return "performance";
        case WebcamTrackingQuality::balanced: return "balanced";
        case WebcamTrackingQuality::accuracy: return "accuracy";
    }

    jassertfalse;
    return "balanced";
}

std::optional<WebcamTrackingQuality> webcamTrackingQualityFromStableId (
    const juce::String& value)
{
    const auto normalised = value.trim().toLowerCase();
    if (normalised == "performance")
        return WebcamTrackingQuality::performance;
    if (normalised == "balanced")
        return WebcamTrackingQuality::balanced;
    if (normalised == "accuracy")
        return WebcamTrackingQuality::accuracy;
    return std::nullopt;
}

juce::String headTrackingSourceIdentity (
    const HeadTrackingRuntimeSnapshot& snapshot)
{
    if (snapshot.config.inputSource == HeadTrackingInputSource::openTrackUdp)
    {
        return "opentrack/v1;udp=127.0.0.1:"
             + juce::String (snapshot.config.openTrackPort)
             + ";x=centimetres";
    }

    const auto cameraName = snapshot.config.managedWebcam.cameraName.trim().toLowerCase();
    juce::String cameraIdentity;
    if (cameraName.isEmpty())
        cameraIdentity = "camera-index="
                       + juce::String (snapshot.config.managedWebcam.cameraIndex);
    else
        cameraIdentity = "camera-name-hash64="
                       + juce::String::toHexString (cameraName.hashCode64());
    if (snapshot.config.managedWebcam.cameraNameIsAmbiguous)
        cameraIdentity += ";camera-index=" + juce::String (snapshot.config.managedWebcam.cameraIndex);

    // v1 used swapped image axes and included optional pupil placeholders.
    // A v1 calibration or measured anchor must never drive the corrected X.
    return "webcam-osf/v2;" + cameraIdentity
         + ";x=face66-mean/image-width";
}

bool HeadTrackingService::isValidConfig (const HeadTrackingConfig& value) noexcept
{
    if (value.openTrackPort < 0 || value.openTrackPort > 65535
        || ! std::isfinite (value.staleTimeoutSeconds)
        || value.staleTimeoutSeconds < minimumStaleTimeoutSeconds
        || value.staleTimeoutSeconds > maximumStaleTimeoutSeconds
        || ! isValidInputSource (value.inputSource))
    {
        return false;
    }

    if (value.inputSource != HeadTrackingInputSource::managedWebcam)
        return true;

    if (! isValidWebcamQuality (value.managedWebcam.quality)
        || value.managedWebcam.cameraIndex < -1
        || value.managedWebcam.cameraIndex > maximumManagedWebcamIndex
        || value.managedWebcam.requestedFramesPerSecond < 1
        || value.managedWebcam.requestedFramesPerSecond
               > maximumManagedWebcamFramesPerSecond)
    {
        return false;
    }

    return ! value.enabled
        || value.managedWebcam.cameraIndex >= 0
        || value.managedWebcam.cameraName.trim().isNotEmpty();
}

HeadTrackingConfigRequestToken HeadTrackingService::reserveConfigRequest() noexcept
{
    const juce::ScopedLock orderGuard (requestOrderLock);
    return latestConfigRequest.fetch_add (1, std::memory_order_acq_rel) + 1;
}

bool HeadTrackingService::commitConfigRequestIfLatest (
    HeadTrackingConfigRequestToken request) noexcept
{
    const juce::ScopedLock orderGuard (requestOrderLock);
    return request != 0
        && request == latestConfigRequest.load (std::memory_order_acquire);
}

HeadTrackingConfigApplyResult HeadTrackingService::applyConfigRequest (
    HeadTrackingConfigRequestToken request, HeadTrackingConfig desired,
    ManagedWebcamSelectionPolicy selectionPolicy)
{
    return applyConfigRequestImpl (request, std::move (desired), selectionPolicy, false);
}

HeadTrackingConfigApplyResult HeadTrackingService::restartInputRequest (
    HeadTrackingConfigRequestToken request)
{
    return applyConfigRequestImpl (request, {}, ManagedWebcamSelectionPolicy::savedName, true);
}

HeadTrackingConfigApplyResult HeadTrackingService::applyConfigRequestImpl (
    HeadTrackingConfigRequestToken request, HeadTrackingConfig desired,
    ManagedWebcamSelectionPolicy selectionPolicy, bool forceRestart)
{
    const juce::ScopedLock lifecycleGuard (lifecycleLock);
    // Capture the current config only after any earlier committed lifecycle job.
    if (forceRestart)
    {
        const juce::ScopedLock lock (stateLock);
        // A restart that overtakes start-up still means the saved input.
        desired = announcedStartup.value_or (currentConfig);
    }
    HeadTrackingConfigApplyResult result;
    bool requestWasSuperseded = false;
    if (request == 0
        || request != latestConfigRequest.load (std::memory_order_acquire))
    {
        result.status = HeadTrackingConfigApplyStatus::superseded;
        result.error = "A newer head tracking configuration request superseded this request.";
    }
    else if (applyConfigUnderLifecycleLock (request, std::move (desired), result.error,
                                            selectionPolicy, requestWasSuperseded, forceRestart))
    {
        result.status = HeadTrackingConfigApplyStatus::applied;
    }
    else if (requestWasSuperseded)
    {
        result.status = HeadTrackingConfigApplyStatus::superseded;
    }

    // A superseded request leaves the announcement to the newer one.
    if (result.status != HeadTrackingConfigApplyStatus::superseded)
    {
        const juce::ScopedLock lock (stateLock);
        announcedStartup.reset();
    }

    // The caller must persist the result of its own operation, not a later
    // worker's configuration observed after this lifecycle lock is released.
    result.resolvedConfig = config();
    return result;
}

bool HeadTrackingService::applyConfig (HeadTrackingConfig desired, juce::String& error,
                                       ManagedWebcamSelectionPolicy selectionPolicy)
{
    const auto result = applyConfigRequest (
        reserveConfigRequest(), std::move (desired), selectionPolicy);
    error = result.error;
    return result.succeeded();
}

bool HeadTrackingService::applyConfigUnderLifecycleLock (
    HeadTrackingConfigRequestToken request, HeadTrackingConfig desired,
    juce::String& error, ManagedWebcamSelectionPolicy selectionPolicy,
    bool& requestWasSuperseded, bool forceRestart)
{
    error = {};
    requestWasSuperseded = false;
    if (ux_lab::isReviewMode()) {error=ux_lab::disconnectedReason();return false;}
    const auto commitIfLatest = [this, request, &error, &requestWasSuperseded]
    {
        if (commitConfigRequestIfLatest (request))
            return true;

        requestWasSuperseded = true;
        error = "A newer head tracking configuration request superseded this request.";
        return false;
    };

    if (currentWorkerShouldExit())
    {
        error = "Head tracking configuration was cancelled during shutdown.";
        return false;
    }
    const auto previous = config();
    const auto previousRuntime = snapshot();
    const auto previousSourceWasActive = previousRuntime.source.active;

    const auto retainFailedConfigWhenNoSourceIsActive = [this, &desired, &error,
                                                          previousSourceWasActive]
    {
        if (previousSourceWasActive)
            return;

        std::unique_ptr<ManagedOpenSeeFaceSource> inactiveManagedSource;
        {
            const juce::ScopedLock lock (stateLock);
            inactiveManagedSource = std::move (managedWebcamSource);
            currentConfig = desired;
            referenceSample.reset();
            previousReferenceSample.reset();
            ++referenceGeneration;
            lastConfigurationError = error;
        }

        if (inactiveManagedSource != nullptr)
            inactiveManagedSource->stop();
    };

    if (! isValidConfig (desired))
    {
        if (! commitIfLatest())
            return false;
        error = desired.enabled && desired.inputSource == HeadTrackingInputSource::managedWebcam
                    && desired.managedWebcam.cameraIndex < 0 && desired.managedWebcam.cameraName.trim().isEmpty()
            ? "No camera is selected for the built-in webcam."
            : "Head tracking requires a UDP port from 0 to 65535, a stale timeout from 50 to 5000 ms, "
              "a webcam frame rate from 1 to 240 FPS, and a selected camera for managed webcam input.";
        if (desired.enabled)
            retainFailedConfigWhenNoSourceIsActive();
        return false;
    }

    // A pose has to outlive the gap to the next one, or tracking flickers.
    if (desired.inputSource == HeadTrackingInputSource::managedWebcam)
        desired.staleTimeoutSeconds = juce::jmax (desired.staleTimeoutSeconds,
            std::ceil (2500.0 / desired.managedWebcam.requestedFramesPerSecond) * 0.001);

    if (! desired.enabled)
    {
        if (! commitIfLatest())
            return false;

        std::unique_ptr<ManagedOpenSeeFaceSource> managedToStop;
        {
            const juce::ScopedLock lock (stateLock);
            managedToStop = std::move (managedWebcamSource);
            currentConfig = std::move (desired);
            referenceSample.reset();
            previousReferenceSample.reset();
            ++referenceGeneration;
            lastConfigurationError = {};
        }

        if (managedToStop != nullptr)
            managedToStop->stop();
        receiver.stopListening();
        return true;
    }

    if (desired.inputSource == HeadTrackingInputSource::openTrackUdp)
    {
        const auto receiverState = receiver.snapshot();
        const auto needsRestart = forceRestart || ! previous.enabled
                               || previous.inputSource != HeadTrackingInputSource::openTrackUdp
                               || previous.openTrackPort != desired.openTrackPort
                               || ! receiverState.listening;
        if (! needsRestart)
        {
            if (! commitIfLatest())
                return false;
            const juce::ScopedLock lock (stateLock);
            currentConfig = std::move (desired);
            lastConfigurationError = {};
            return true;
        }

        if (! commitIfLatest())
            return false;

        if (forceRestart)
        {
            {
                const juce::ScopedLock lock (stateLock);
                referenceSample.reset();
                previousReferenceSample.reset();
                ++referenceGeneration;
            }
            // A same-port force restart must release the old binding first.
            receiver.stopListening();
        }

        if (! receiver.startListening (desired.openTrackPort, error))
        {
            retainFailedConfigWhenNoSourceIsActive();
            return false;
        }

        std::unique_ptr<ManagedOpenSeeFaceSource> managedToStop;
        {
            const juce::ScopedLock lock (stateLock);
            managedToStop = std::move (managedWebcamSource);
            committedUdpSessionGeneration = receiver.snapshot().sessionGeneration;
            currentConfig = std::move (desired);
            referenceSample.reset();
            previousReferenceSample.reset();
            ++referenceGeneration;
            lastConfigurationError = {};
        }

        if (managedToStop != nullptr)
            managedToStop->stop();
        return true;
    }

    if (! forceRestart && previous.enabled
        && previous.inputSource == HeadTrackingInputSource::managedWebcam
        && previousSourceWasActive
        && previousRuntime.state == HeadTrackingRuntimeState::tracking
        && previousRuntime.freshness.isUsable()
        && selectionPolicy == ManagedWebcamSelectionPolicy::savedName
        && sameManagedWebcamRuntimeConfig (previous.managedWebcam,
                                           desired.managedWebcam))
    {
        if (! commitIfLatest())
            return false;
        const juce::ScopedLock lock (stateLock);
        currentConfig = std::move (desired);
        lastConfigurationError = {};
        return true;
    }

    const auto cameraList = webcamBackend.listCameras
        ? webcamBackend.listCameras (desired.managedWebcam.helperExecutableOverride)
        : listManagedWebcamCameras (desired.managedWebcam.helperExecutableOverride);
    const auto cameraResolution = resolveManagedWebcamCamera (
        desired.managedWebcam, cameraList, selectionPolicy);
    if (! cameraResolution.succeeded())
    {
        error = cameraResolution.error;
        if (! commitIfLatest())
            return false;
        retainFailedConfigWhenNoSourceIsActive();
        return false;
    }
    desired.managedWebcam = cameraResolution.config;

    const auto samePhysicalCamera = previous.enabled
        && previous.inputSource == HeadTrackingInputSource::managedWebcam
        && previousSourceWasActive
        && managedWebcamSelectionsReferToSamePhysicalCamera (
            previous.managedWebcam, desired.managedWebcam);

    // A helper can exit between readiness and cutover. Recheck under
    // the publication lock before retiring any active source or reference.
    std::unique_ptr<ManagedOpenSeeFaceSource> managedToStop;
    const auto publishWebcam = [this, &managedToStop] (std::unique_ptr<ManagedOpenSeeFaceSource>& source,
                                                      const HeadTrackingConfig& configToPublish,
                                                      juce::String& failure)
    {
        const juce::ScopedLock lock (stateLock);
        const auto ready = source->snapshot();
        if (! ready.requested || ! ready.receiver.listening || ! ready.process.running
            || ready.lastError.isNotEmpty())
        {
            failure = ready.lastError.isNotEmpty() ? ready.lastError
                : juce::String ("Managed webcam helper or loopback receiver is not running.");
            return false;
        }

        managedToStop = std::move (managedWebcamSource);
        managedWebcamSource = std::move (source);
        currentConfig = configToPublish;
        referenceSample.reset();
        previousReferenceSample.reset();
        ++referenceGeneration;
        lastConfigurationError = {};
        return true;
    };

    if (samePhysicalCamera)
    {
        // A same-device replacement must stop the existing helper first. This
        // is the irreversible cutover and therefore the request's commit point.
        if (! commitIfLatest())
            return false;

        std::unique_ptr<ManagedOpenSeeFaceSource> previousSource;
        {
            const juce::ScopedLock lock (stateLock);
            previousSource = std::move (managedWebcamSource);
            referenceSample.reset();
            previousReferenceSample.reset();
            ++referenceGeneration;
        }
        if (previousSource != nullptr)
            previousSource->stop();

        auto candidate = createWebcamSource();
        juce::String candidateError;
        if (candidate->start (makeManagedSourceConfig (desired.managedWebcam, webcamBackend.startupTimeoutMs),
                              candidateError)
            && publishWebcam (candidate, desired, candidateError))
            return true;
        candidate.reset(); // Release the same camera before a rollback.

        if (currentWorkerShouldExit())
        {
            error = "Managed webcam reconfiguration was cancelled during shutdown: "
                  + candidateError;
            const juce::ScopedLock lock (stateLock);
            managedWebcamSource.reset();
            currentConfig = previous;
            referenceSample.reset();
            previousReferenceSample.reset();
            ++referenceGeneration;
            lastConfigurationError = error;
            return false;
        }

        auto rollback = createWebcamSource();
        juce::String rollbackError;
        if (rollback->start (makeManagedSourceConfig (previous.managedWebcam, webcamBackend.startupTimeoutMs),
                             rollbackError)
            && publishWebcam (rollback, previous, rollbackError))
        {
            error = "Managed webcam reconfiguration failed; the previous configuration was restored: "
                  + candidateError;
            return false;
        }

        error = "Managed webcam reconfiguration failed: " + candidateError
              + " Rollback also failed: " + rollbackError;
        const juce::ScopedLock lock (stateLock);
        managedWebcamSource.reset();
        currentConfig = previous;
        referenceSample.reset();
        previousReferenceSample.reset();
        ++referenceGeneration;
        lastConfigurationError = error;
        return false;
    }

    // A different camera can become ready without disturbing the active one.
    // If superseded during readiness, discard only the unused candidate.
    auto candidate = createWebcamSource();
    const auto started = candidate->start (
        makeManagedSourceConfig (desired.managedWebcam, webcamBackend.startupTimeoutMs), error);
    if (! commitIfLatest())
        return false;
    if (! started || ! publishWebcam (candidate, desired, error))
    {
        retainFailedConfigWhenNoSourceIsActive();
        return false;
    }

    receiver.stopListening();
    if (managedToStop != nullptr)
        managedToStop->stop();
    return true;
}

std::unique_ptr<ManagedOpenSeeFaceSource> HeadTrackingService::createWebcamSource() const
{
    return webcamBackend.createSource ? webcamBackend.createSource()
                                      : std::make_unique<ManagedOpenSeeFaceSource>();
}

HeadTrackingConfig HeadTrackingService::config() const
{
    const juce::ScopedLock lock (stateLock);
    return currentConfig;
}

HeadTrackingRuntimeSnapshot HeadTrackingService::snapshot() const
{
    HeadTrackingRuntimeSnapshot result;
    std::optional<PoseSample> reference;
    std::optional<ManagedOpenSeeFaceSourceSnapshot> managedSnapshot;
    OpenTrackUdpReceiverSnapshot receiverSnapshot;
    juce::String configurationError;
    {
        const juce::ScopedLock lock (stateLock);
        if (announcedStartup.has_value() && ! currentConfig.enabled)
        {
            result.config = *announcedStartup;
            result.referenceGeneration = referenceGeneration;
            result.source.source = result.config.inputSource;
            result.source.deviceName = result.config.managedWebcam.cameraName;
            result.state = HeadTrackingRuntimeState::listening;
            result.statusMessage = "Starting the saved tracking input";
            return result;
        }
        result.config = currentConfig;
        if (currentConfig.inputSource == HeadTrackingInputSource::openTrackUdp)
        {
            // Read adapter and service metadata as one bounded snapshot. Never
            // take lifecycleLock here: it can wait for a helper or UDP shutdown.
            receiverSnapshot = receiver.snapshot();
            if (currentConfig.enabled
                && receiverSnapshot.sessionGeneration != committedUdpSessionGeneration)
            {
                // startListening has cut over but applyConfig has not published
                // its new reference/config yet. Do not expose either session's
                // pose/reference until that publication completes.
                result.referenceGeneration = referenceGeneration;
                result.source.source = currentConfig.inputSource;
                result.state = HeadTrackingRuntimeState::listening;
                result.statusMessage = "Changing tracking input; waiting for the new session.";
                return result;
            }
        }
        reference = referenceSample;
        result.referenceGeneration = referenceGeneration;
        result.canRestoreReference = previousReferenceSample.has_value();
        configurationError = lastConfigurationError;
        if (managedWebcamSource != nullptr)
            managedSnapshot = managedWebcamSource->snapshot();
    }

    result.source.source = result.config.inputSource;
    result.source.lastError = configurationError;
    result.hasReferencePose = reference.has_value();
    result.referenceSample = reference;

    if (result.config.inputSource == HeadTrackingInputSource::openTrackUdp)
    {
        result.source.active = result.config.enabled && receiverSnapshot.listening;
        result.source.receiverListening = receiverSnapshot.listening;
        result.source.boundLoopbackPort = receiverSnapshot.boundPort;
        result.source.latestPose = receiverSnapshot.latestPose;
        result.source.acceptedSamples = receiverSnapshot.acceptedPackets;
        result.source.rejectedSamples = receiverSnapshot.rejectedPackets;
        result.source.backendName = "OpenTrack UDP";
        if (result.source.lastError.isEmpty())
            result.source.lastError = receiverSnapshot.lastLifecycleError;
    }
    else
    {
        result.source.backendName = "Built-in Webcam (OpenSeeFace)";
        result.source.deviceName = result.config.managedWebcam.cameraName;
        if (result.source.deviceName.isEmpty() && result.config.managedWebcam.cameraIndex >= 0)
            result.source.deviceName = "Camera " + juce::String (result.config.managedWebcam.cameraIndex);

        if (managedSnapshot.has_value())
        {
            const auto& managed = *managedSnapshot;
            result.source.receiverListening = managed.receiver.listening;
            result.source.helperRunning = managed.process.running;
            result.source.active = result.config.enabled && managed.requested
                                && managed.receiver.listening && managed.process.running;
            result.source.boundLoopbackPort = managed.receiver.boundPort;
            result.source.latestPose = managed.receiver.latestPose;
            result.source.acceptedSamples = managed.receiver.acceptedDatagrams;
            result.source.rejectedSamples = managed.receiver.rejectedDatagrams;
            if (managed.receiver.latestFrame.has_value())
            {
                result.source.webcamFrame = managed.receiver.latestFrame;
                result.source.rawLandmarkScore = managed.receiver.latestFrame->meanRawLandmarkConfidence;
                result.source.fitError = managed.receiver.latestFrame->fit3DError;
            }
            if (managed.process.processId != 0)
                result.source.processId = managed.process.processId;
            result.source.exitCode = managed.process.exitCode;
            if (result.source.lastError.isEmpty())
                result.source.lastError = managed.lastError;
        }
    }

    if (! result.config.enabled)
    {
        result.state = HeadTrackingRuntimeState::disabled;
        result.statusMessage = "Disabled";
        return result;
    }

    if (! result.source.active || result.source.lastError.isNotEmpty())
    {
        result.state = HeadTrackingRuntimeState::error;
        result.statusMessage = result.source.lastError;
        if (result.statusMessage.isEmpty())
        {
            result.statusMessage = result.config.inputSource == HeadTrackingInputSource::managedWebcam
                ? juce::String ("Managed webcam helper or loopback receiver is not running.")
                : juce::String ("OpenTrack receiver is not listening.");
        }
        return result;
    }

    const auto* sample = result.source.latestPose.has_value()
        ? &*result.source.latestPose
        : nullptr;
    const auto now = currentMonotonicSeconds();
    result.freshness = classifyFreshness (
        sample, now, FreshnessConfig { result.config.staleTimeoutSeconds });

    if (sample != nullptr && now >= sample->receivedAtSeconds)
    {
        result.sampleAgeSeconds = now - sample->receivedAtSeconds;
        if (reference.has_value())
        {
            result.relativePose = makeRelativePose (sample->pose, reference->pose);
            if (sample->lateralCoordinate.has_value()
                && reference->lateralCoordinate.has_value()
                && sample->lateralCoordinate->space
                    == reference->lateralCoordinate->space)
            {
                result.relativeLateralCoordinate = LateralCoordinate {
                    sample->lateralCoordinate->value
                        - reference->lateralCoordinate->value,
                    sample->lateralCoordinate->space
                };
            }
        }
    }

    switch (result.freshness.freshness)
    {
        case Freshness::missing:
            result.state = HeadTrackingRuntimeState::listening;
            result.statusMessage = result.config.inputSource == HeadTrackingInputSource::managedWebcam
                ? juce::String ("Waiting for a face pose from the built-in webcam")
                : juce::String ("Waiting for OpenTrack pose data");
            break;
        case Freshness::fresh:
            result.state = HeadTrackingRuntimeState::tracking;
            result.statusMessage = reference.has_value() ? "Tracking (recentered)" : "Tracking";
            break;
        case Freshness::stale:
            result.state = HeadTrackingRuntimeState::stale;
            result.statusMessage = "Pose data is stale";
            break;
        case Freshness::invalid:
            result.state = HeadTrackingRuntimeState::error;
            result.statusMessage = "Pose timing or values are invalid";
            break;
    }

    return result;
}

HeadTrackingCameraListResult HeadTrackingService::listManagedWebcamCameras (
    const juce::String& helperExecutableOverride,
    int timeoutMs)
{
    if (ux_lab::isReviewMode()) {HeadTrackingCameraListResult result;result.error=ux_lab::disconnectedReason();return result;}
    juce::File executable;
    if (helperExecutableOverride.trim().isNotEmpty())
        executable = juce::File (helperExecutableOverride.trim());

    const auto backendResult = ManagedOpenSeeFaceSource::listCameras (executable, timeoutMs);
    HeadTrackingCameraListResult result;
    result.devices.reserve (backendResult.devices.size());
    for (const auto& device : backendResult.devices)
        result.devices.push_back ({ device.index, device.name });
    result.diagnosticOutput = backendResult.diagnosticOutput;
    result.error = backendResult.error;
    result.timedOut = backendResult.timedOut;
    return result;
}

ManagedWebcamCameraResolutionResult HeadTrackingService::resolveManagedWebcamCamera (
    const ManagedWebcamConfig& requested,
    const HeadTrackingCameraListResult& cameraList,
    ManagedWebcamSelectionPolicy selectionPolicy)
{
    ManagedWebcamCameraResolutionResult result;
    result.config = requested;
    if (! cameraList.succeeded())
    {
        result.error = cameraList.error.isNotEmpty()
            ? cameraList.error
            : juce::String ("Could not enumerate managed-webcam cameras.");
        return result;
    }

    const auto requestedName = requested.cameraName.trim();
    const auto explicitSelection = selectionPolicy == ManagedWebcamSelectionPolicy::explicitIndexAndName;
    if (explicitSelection && (requested.cameraIndex < 0 || requestedName.isEmpty()))
    {
        result.error = "Select a camera from the current camera list before applying.";
        return result;
    }
    const HeadTrackingCameraDevice* match = nullptr;
    int matchCount = 0;
    for (const auto& device : cameraList.devices)
    {
        const auto nameMatches = device.name.trim().equalsIgnoreCase (requestedName);
        const auto matches = explicitSelection
            ? nameMatches && device.index == requested.cameraIndex
            : requestedName.isNotEmpty() ? nameMatches : device.index == requested.cameraIndex;
        if (matches)
        {
            match = &device;
            ++matchCount;
        }
    }

    if (matchCount == 0)
    {
        result.error = explicitSelection
            ? "The selected camera index and name no longer match the current camera list. Refresh and select it again."
            : requestedName.isNotEmpty()
            ? "The saved camera named ''" + requestedName
                + "'' is not currently available. Select a camera again."
            : "The selected camera index is not currently available.";
        return result;
    }
    if (matchCount != 1)
    {
        result.error = requestedName.isNotEmpty()
            ? "More than one camera has the saved name ''" + requestedName
                + "''. Select the intended camera explicitly."
            : "The helper returned duplicate entries for the selected camera index.";
        return result;
    }

    result.config.cameraIndex = match->index;
    result.config.cameraName = match->name;
    result.config.cameraNameIsAmbiguous = std::count_if (
        cameraList.devices.begin(), cameraList.devices.end(), [&match] (const auto& device)
        { return device.name.trim().equalsIgnoreCase (match->name.trim()); }) > 1;
    return result;
}

bool HeadTrackingService::recenter (juce::String& error)
{
    error = {};
    const auto current = snapshot();
    if (current.state != HeadTrackingRuntimeState::tracking
        || ! current.source.latestPose.has_value()
        || ! current.source.latestPose->lateralCoordinate.has_value())
    {
        error = "A fresh pose with a lateral coordinate is required before recentering.";
        return false;
    }

    const juce::ScopedLock lock (stateLock);
    if (referenceGeneration != current.referenceGeneration
        || (currentConfig.inputSource == HeadTrackingInputSource::openTrackUdp
            && receiver.snapshot().sessionGeneration != committedUdpSessionGeneration))
    {
        error = "The head-tracking source changed while recentering. Try again.";
        return false;
    }
    if (referenceSample.has_value())
        previousReferenceSample = referenceSample;
    referenceSample = *current.source.latestPose;
    ++referenceGeneration;
    return true;
}

bool HeadTrackingService::restorePreviousReference (juce::String& error)
{
    error = {};
    const auto current = snapshot();
    if (current.state != HeadTrackingRuntimeState::tracking || ! current.freshness.isUsable())
    {
        error = "Fresh tracking input is required to restore the previous center.";
        return false;
    }
    const juce::ScopedLock lock (stateLock);
    if (referenceGeneration != current.referenceGeneration || ! previousReferenceSample.has_value()
        || (currentConfig.inputSource == HeadTrackingInputSource::openTrackUdp
            && receiver.snapshot().sessionGeneration != committedUdpSessionGeneration))
    {
        error = "No previous center is available for this input session.";
        return false;
    }
    referenceSample = previousReferenceSample;
    previousReferenceSample.reset();
    ++referenceGeneration;
    return true;
}

void HeadTrackingService::clearReference()
{
    const juce::ScopedLock lock (stateLock);
    if (referenceSample.has_value())
        previousReferenceSample = referenceSample;
    referenceSample.reset();
    ++referenceGeneration;
}

Pose6D HeadTrackingService::makeRelativePose (const Pose6D& pose,
                                              const Pose6D& reference) noexcept
{
    return {
        pose.xCentimetres - reference.xCentimetres,
        pose.yCentimetres - reference.yCentimetres,
        pose.zCentimetres - reference.zCentimetres,
        YawCellSelector::recenterToZero (pose.yawDegrees, reference.yawDegrees),
        YawCellSelector::recenterToZero (pose.pitchDegrees, reference.pitchDegrees),
        YawCellSelector::recenterToZero (pose.rollDegrees, reference.rollDegrees)
    };
}
} // namespace xtc::head_tracking
