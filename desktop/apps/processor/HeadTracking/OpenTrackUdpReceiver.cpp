#include "OpenTrackUdpReceiver.h"

#include <array>

namespace xtc::head_tracking
{
namespace
{
constexpr int receiveWaitTimeoutMs = 100;
constexpr int receiveBufferBytes = 512;
}

OpenTrackUdpReceiver::OpenTrackUdpReceiver()
    : juce::Thread ("SPARC DSP OpenTrack UDP receiver")
{
}

OpenTrackUdpReceiver::~OpenTrackUdpReceiver()
{
    stopListening();

    // The normal control-path stop is bounded. Destruction cannot release the
    // Thread base while run() may still access this object, so after shutdown
    // has aborted socket I/O it waits for the receive loop to leave safely.
    if (isThreadRunning())
    {
        waitForThreadToExit (-1);

        const juce::ScopedLock lock (stateLock);
        socket.reset();
        listening = false;
        boundPort = 0;
    }
}

bool OpenTrackUdpReceiver::startListening (int requestedPort, juce::String& error)
{
    error = {};

    if (requestedPort < 0 || requestedPort > 65535)
    {
        error = "OpenTrack UDP port must be between 0 and 65535.";
        recordStartFailure (error);
        return false;
    }

    bool preserveCurrentListener = false;
    {
        const juce::ScopedLock lock (stateLock);
        preserveCurrentListener = listening;
    }

    // A stopped/error socket may still own its port until control-path cleanup.
    // Release that inactive state before attempting an in-place restart.
    if (! preserveCurrentListener)
    {
        stopListening();
        if (isThreadRunning())
        {
            error = "OpenTrack UDP receiver is still stopping.";
            setLifecycleError (error, false);
            return false;
        }
    }

    // Bind a replacement before disturbing a healthy current listener. This
    // keeps configuration changes transactional when a different requested
    // port is unavailable.
    auto newSocket = std::make_unique<juce::DatagramSocket>();
    if (! newSocket->bindToPort (requestedPort, "127.0.0.1"))
    {
        error = "Could not bind OpenTrack UDP receiver to 127.0.0.1:" + juce::String (requestedPort) + ".";
        recordStartFailure (error);
        return false;
    }

    const auto resolvedPort = newSocket->getBoundPort();
    if (resolvedPort <= 0)
    {
        newSocket->shutdown();
        error = "OpenTrack UDP receiver did not obtain a valid loopback port.";
        recordStartFailure (error);
        return false;
    }

    if (preserveCurrentListener)
    {
        stopListening();
        if (isThreadRunning())
        {
            newSocket->shutdown();
            error = "OpenTrack UDP receiver is still stopping.";
            setLifecycleError (error, false);
            return false;
        }
    }

    {
        const juce::ScopedLock lock (stateLock);
        socket = std::move (newSocket);
        listening = true;
        boundPort = resolvedPort;
        ++sessionGeneration;
        latestPose.reset();
        acceptedPackets = 0;
        rejectedPackets = 0;
        lastParseError = OpenTrackUdpParseError::none;
        lastLifecycleError = {};
    }

    startThread (juce::Thread::Priority::normal);
    return true;
}

void OpenTrackUdpReceiver::stopListening()
{
    signalThreadShouldExit();

    juce::DatagramSocket* socketToShutdown = nullptr;
    {
        const juce::ScopedLock lock (stateLock);
        socketToShutdown = socket.get();
    }

    if (socketToShutdown != nullptr)
        socketToShutdown->shutdown();

    if (isThreadRunning() && ! waitForThreadToExit (1500))
    {
        // The thread still owns the socket pointer. Retaining it is safer than
        // releasing storage it could still be polling; a later stop/destructor
        // may retry after shutdown has unblocked the read.
        setLifecycleError ("OpenTrack UDP receiver did not stop within 1500 ms.", false);
        return;
    }

    {
        const juce::ScopedLock lock (stateLock);
        socket.reset();
        listening = false;
        boundPort = 0;
        lastLifecycleError = {};
    }
}

OpenTrackUdpReceiverSnapshot OpenTrackUdpReceiver::snapshot() const
{
    const juce::ScopedLock lock (stateLock);
    return { listening,
             boundPort,
             latestPose,
             acceptedPackets,
             rejectedPackets,
             lastParseError,
             lastLifecycleError,
             sessionGeneration };
}

double OpenTrackUdpReceiver::nowSeconds() noexcept
{
    return juce::Time::getMillisecondCounterHiRes() * 0.001;
}

void OpenTrackUdpReceiver::setLifecycleError (const juce::String& error, bool shouldListen) noexcept
{
    const juce::ScopedLock lock (stateLock);
    lastLifecycleError = error;
    listening = shouldListen;
}

void OpenTrackUdpReceiver::recordStartFailure (const juce::String& error) noexcept
{
    const juce::ScopedLock lock (stateLock);
    // A rejected replacement request is not a failure of the listener that is
    // already receiving successfully.
    if (! listening)
        lastLifecycleError = error;
}

void OpenTrackUdpReceiver::run()
{
    std::array<std::byte, receiveBufferBytes> buffer {};

    while (! threadShouldExit())
    {
        juce::DatagramSocket* activeSocket = nullptr;
        {
            const juce::ScopedLock lock (stateLock);
            activeSocket = socket.get();
        }

        if (activeSocket == nullptr)
            return;

        const auto ready = activeSocket->waitUntilReady (true, receiveWaitTimeoutMs);
        if (threadShouldExit())
            return;

        if (ready == 0)
            continue;

        if (ready < 0)
        {
            setLifecycleError ("OpenTrack UDP receiver wait failed.", false);
            return;
        }

        const auto bytesRead = activeSocket->read (buffer.data(), (int) buffer.size(), false);
        if (threadShouldExit())
            return;

        if (bytesRead < 0)
        {
            setLifecycleError ("OpenTrack UDP receiver read failed.", false);
            return;
        }

        if (bytesRead == 0)
            continue;

        const auto parsed = OpenTrackUdpParser::parse (
            std::span<const std::byte> { buffer.data(), (size_t) bytesRead });

        const juce::ScopedLock lock (stateLock);
        if (! parsed.succeeded())
        {
            ++rejectedPackets;
            lastParseError = parsed.error;
            continue;
        }

        latestPose = PoseSample {
            parsed.pose,
            nowSeconds(),
            ++nextSequence,
            LateralCoordinate { parsed.pose.xCentimetres,
                                LateralCoordinateSpace::openTrackXCentimetres }
        };
        ++acceptedPackets;
        lastParseError = OpenTrackUdpParseError::none;
    }
}
} // namespace xtc::head_tracking
