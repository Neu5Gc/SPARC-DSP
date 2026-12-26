#include "ManagedOpenSeeFaceSource.h"
#include "PackagedTrackingRuntime.h"

namespace xtc::head_tracking
{
ManagedOpenSeeFaceSource::ManagedOpenSeeFaceSource (std::unique_ptr<ManagedOpenSeeFaceProcess> helper)
    : process (helper != nullptr ? std::move (helper) : std::make_unique<ManagedOpenSeeFaceProcess>())
{
}

ManagedOpenSeeFaceSource::~ManagedOpenSeeFaceSource()
{
    stop();
}

OpenSeeFaceCameraListResult ManagedOpenSeeFaceSource::listCameras (
    const juce::File& executable,
    int timeoutMs)
{
    const auto bundled=resolveInstallation();
    if(executable==juce::File{}||executable==bundled.executable)
    {
        OpenSeeFaceCameraListResult result;
        if(!verifyPackagedTrackingRuntime(bundled.executable.getParentDirectory().getParentDirectory(),result.error))return result;
    }
    return ManagedOpenSeeFaceProcess::listCameras (
        executable == juce::File{} ? bundled.executable : executable, timeoutMs);
}

OpenSeeFaceInstallation ManagedOpenSeeFaceSource::resolveInstallation (
    const juce::File& executableOverride,
    const juce::File& modelDirectoryOverride)
{
    const auto helperRoot = trackingRuntimeRoot();
    return {
        executableOverride.getFullPathName().isNotEmpty()
            ? executableOverride
            : helperRoot.getChildFile ("Binary").getChildFile ("facetracker.exe"),
        modelDirectoryOverride.getFullPathName().isNotEmpty()
            ? modelDirectoryOverride
            : helperRoot.getChildFile ("models")
    };
}

bool ManagedOpenSeeFaceSource::start (
    const ManagedOpenSeeFaceSourceConfig& config,
    juce::String& error)
{
    error = {};
    if (config.readinessTimeoutMs < 100 || config.readinessTimeoutMs > 30000)
    {
        error = "OpenSeeFace readiness timeout must be between 100 and 30000 ms.";
        return false;
    }

    const auto bundled=resolveInstallation();
    if((config.executable==juce::File{}||config.executable==bundled.executable)
        &&!verifyPackagedTrackingRuntime(bundled.executable.getParentDirectory().getParentDirectory(),error))return false;

    juce::String stopError;
    const auto previousProcessStopped = process->stop (1500, stopError);
    receiver.stopListening();
    {
        const juce::ScopedLock lock (stateLock);
        requested = false;
        lastError = stopError;
    }
    if (! previousProcessStopped)
    {
        error = "Could not replace the previous OpenSeeFace source: " + stopError;
        return false;
    }

    auto effectiveConfig = config;
    const auto installation = config.executable == juce::File{} ? bundled
        : resolveInstallation (config.executable, config.modelDirectory);
    effectiveConfig.executable = installation.executable;
    effectiveConfig.modelDirectory = installation.modelDirectory;

    juce::String receiverError;
    if (! receiver.startListening (receiverError))
    {
        error = receiverError;
        const juce::ScopedLock lock (stateLock);
        lastError = error;
        return false;
    }

    const auto receiverState = receiver.snapshot();
    ManagedOpenSeeFaceProcessConfig processConfig;
    processConfig.executable = effectiveConfig.executable;
    processConfig.modelDirectory = effectiveConfig.modelDirectory;
    processConfig.cameraIndex = effectiveConfig.cameraIndex;
    processConfig.targetPort = receiverState.boundPort;
    processConfig.width = effectiveConfig.width;
    processConfig.height = effectiveConfig.height;
    processConfig.framesPerSecond = effectiveConfig.framesPerSecond;
    processConfig.maximumThreads = effectiveConfig.maximumThreads;
    processConfig.model = effectiveConfig.model;

    if (! process->start (processConfig, error))
    {
        receiver.stopListening();
        const juce::ScopedLock lock (stateLock);
        lastError = error;
        return false;
    }

    {
        const juce::ScopedLock lock (stateLock);
        currentConfig = effectiveConfig;
        requested = true;
        lastError = {};
    }

    const auto failReadiness = [this, &error] (juce::String failure)
    {
        juce::String stopError;
        if (! process->stop (1500, stopError) && stopError.isNotEmpty())
            failure += " Cleanup also failed: " + stopError;
        receiver.stopListening();

        const juce::ScopedLock lock (stateLock);
        requested = false;
        lastError = failure;
        error = std::move (failure);
        return false;
    };

    const auto deadline = juce::Time::getMillisecondCounterHiRes()
                        + static_cast<double> (effectiveConfig.readinessTimeoutMs);
    for (;;)
    {
        if (auto* job = juce::ThreadPoolJob::getCurrentThreadPoolJob();
            job != nullptr && job->shouldExit())
        {
            return failReadiness ("OpenSeeFace readiness wait was cancelled.");
        }

        const auto receiverStateNow = receiver.snapshot();
        if (receiverStateNow.lastLifecycleError.isNotEmpty())
            return failReadiness ("OpenSeeFace receiver failed while waiting for a pose: "
                                  + receiverStateNow.lastLifecycleError);

        const auto processState = process->snapshot();
        if (! processState.running)
        {
            // The helper may print its failure just before a clean exit. Give
            // its dedicated drainer a short, bounded chance to retain that
            // diagnosis; snapshots themselves never perform pipe I/O.
            auto diagnosedState = processState;
            const auto diagnosisDeadline = juce::Time::getMillisecondCounterHiRes()
                                         + 100.0;
            while (diagnosedState.exitCode.has_value()
                   && diagnosedState.lastError.startsWithIgnoreCase (
                          "OpenSeeFace exited with code")
                   && juce::Time::getMillisecondCounterHiRes() < diagnosisDeadline)
            {
                juce::Thread::sleep (10);
                diagnosedState = process->snapshot();
            }

            auto failure = diagnosedState.lastError;
            if (failure.isEmpty() && diagnosedState.exitCode.has_value())
                failure = "OpenSeeFace exited with code "
                        + juce::String ((int) *diagnosedState.exitCode) + ".";
            if (failure.isEmpty())
                failure = "OpenSeeFace exited before producing a valid pose.";
            return failReadiness (failure);
        }

        // A final datagram can outlive its sender. Check both endpoints
        // before accepting a pose or the no-face timeout.
        if (! receiverStateNow.listening)
            return failReadiness ("Managed webcam helper or loopback receiver is not running.");

        const auto nowSeconds = OpenSeeFaceUdpReceiver::nowSeconds();
        if (receiverStateNow.latestPose.has_value()
            && classifyFreshness (&*receiverStateNow.latestPose, nowSeconds).freshness
                   == Freshness::fresh)
        {
            return true;
        }

        // The helper has kept the camera for the whole period. Nobody sitting in
        // front of it yet is not a failure, so leave it running.
        if (juce::Time::getMillisecondCounterHiRes() >= deadline)
            return true;

        juce::Thread::sleep (10);
    }
}

void ManagedOpenSeeFaceSource::stop() noexcept
{
    juce::String processError;
    process->stop (1500, processError);
    receiver.stopListening();

    const juce::ScopedLock lock (stateLock);
    requested = false;
    lastError = processError;
}

ManagedOpenSeeFaceSourceSnapshot ManagedOpenSeeFaceSource::snapshot() const
{
    ManagedOpenSeeFaceSourceSnapshot result;
    {
        const juce::ScopedLock lock (stateLock);
        result.config = currentConfig;
        result.requested = requested;
        result.lastError = lastError;
    }
    result.receiver = receiver.snapshot();
    result.process = process->snapshot();
    if (result.requested && ! result.process.running
        && result.process.exitCode.has_value() && result.lastError.isEmpty())
    {
        result.lastError = "OpenSeeFace exited with code "
                         + juce::String ((int) *result.process.exitCode) + ".";
    }
    if (result.lastError.isEmpty() && result.process.lastError.isNotEmpty())
        result.lastError = result.process.lastError;
    if (result.lastError.isEmpty() && result.receiver.lastLifecycleError.isNotEmpty())
        result.lastError = result.receiver.lastLifecycleError;
    return result;
}
} // namespace xtc::head_tracking
